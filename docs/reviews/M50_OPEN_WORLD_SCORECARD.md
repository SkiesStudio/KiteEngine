# M50 open-world scorecard

**Decision on 12 December 2026 — Hold.** All six Release trials on `2c5c2934` and the six earlier trials on `c6523b29` exceeded the frame p95, frame p99 and streaming p99 limits in the [plan](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/PLAN.md#desktop-reference-profile). The test and independent analyzer returned failure. Both completed their measurements. M50 has no release score.

## Desktop traversal on `2c5c2934`

The test presented 120 warmup frames and 1,000 measured frames in each trial. All times are milliseconds. The last column counts measured frames above 50 ms. Each trial must meet frame p95 ≤ 16.67, frame p99 ≤ 25 and pump p99 ≤ 2. The GPU column records the latest available GPU timestamp sample. Use the resolved frame index for attribution.

| API | Trial | Frame p50 | Frame p95 | Frame p99 | Max | GPU p95 | Pump p99 | Forward / reverse | Over 50 ms |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| d3d12 | 1 | 21.25 | 29.70 | 36.13 | 50.92 | 9.53 | 2.71 | 1 / 1 | 1 |
| d3d12 | 2 | 21.40 | 28.49 | 31.71 | 49.98 | 10.74 | 2.53 | 1 / 1 | 0 |
| d3d12 | 3 | 20.94 | 29.11 | 31.87 | 50.21 | 10.62 | 2.56 | 1 / 1 | 1 |
| vulkan | 1 | 20.26 | 31.54 | 33.78 | 38.45 | 10.53 | 2.66 | 1 / 1 | 0 |
| vulkan | 2 | 20.85 | 31.41 | 35.47 | 39.51 | 10.24 | 2.69 | 1 / 1 | 0 |
| vulkan | 3 | 20.88 | 30.01 | 33.86 | 47.73 | 8.28 | 2.88 | 1 / 1 | 0 |

### Comparison with the original traversal

The [latest measurements](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/traversal-local.json) and [raw frame archive](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/traversal-local.zip) cover the [group publication change](../../Engine/Scene/src/WorldPartitionSystem_Lifecycle.cpp) and the early HLOD eligibility check. All 256 cell hashes, the authored histogram, route, camera cuts, trial lengths and render settings matched the first six runs. The host description comes from the first measurement set. The same machine ran both sets.

- The median of the six pump p99 values fell from 4.78 to 2.68 ms, a 44% reduction. Each new trial still had 165–223 frames above 2 ms. Each presented all 1,120 requested frames, switched in both directions and drained the planner and live entities to zero. No trial reported a grid scratch fallback or NRI error.
- Frame pacing worsened. The median of the six frame p95 values rose from 28.00 to 29.85 ms. Each new trial had 65–68 measured frames with no fully resident cell, down from 97–100. At the boundary the peak live population reached 15,628 in each new trial, up from 14,153–14,537. High-speed extraction p95 was 9.13–11.91 ms, previously 7.19–8.55 ms. A fixed camera route does not guarantee identical numbers of active or rendered objects.
- Frame 833 in D3D12 trials 1 and 3 exceeded 50 ms on revisit. Both included a submitted proxy, about 2.01 ms in the pump and 30.26–30.57 ms in extraction. Isolate the first proxy upload and per-mesh extraction costs before attributing these spikes to a single operation.
- The benchmark calls the stream pump directly. The host still reconciles world transforms at the regular fixed phase. The measured pump reduction applies to the traversal fixture. A complete gameplay frame also includes fixed-step work and subsystem updates.

## Earlier traversal on `c6523b29`

| API | Trial | Frame p50 | Frame p95 | Frame p99 | Max | GPU p95 | Pump p99 | Forward / reverse | Over 50 ms |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| d3d12 | 1 | 19.11 | 28.20 | 30.84 | 47.12 | 7.47 | 4.73 | 1 / 1 | 0 |
| d3d12 | 2 | 19.15 | 28.67 | 32.76 | 51.49 | 9.50 | 4.80 | 1 / 1 | 1 |
| d3d12 | 3 | 19.79 | 27.72 | 30.65 | 52.07 | 8.84 | 4.83 | 1 / 1 | 1 |
| vulkan | 1 | 19.93 | 28.01 | 32.58 | 35.92 | 7.91 | 4.70 | 1 / 1 | 0 |
| vulkan | 2 | 19.52 | 27.76 | 32.62 | 37.56 | 7.69 | 4.77 | 1 / 1 | 0 |
| vulkan | 3 | 19.32 | 28.00 | 32.05 | 36.23 | 7.77 | 4.79 | 1 / 1 | 0 |

- All 6,000 measured frames used the spatial grid, with zero scratch fallbacks. Every trial reported one detail-to-proxy and one proxy-to-detail change in the monitored cell. These counters cover extraction and submission. Pixel-level visibility still needs independent reference masks for every view.
- The highest observed live entity count was 15,628. The peak planner reservation was 59,047,884 bytes. Every trial drained to zero reserved bytes and zero entities. This measures logical reservations. Whole-process, staging, GPU and deferred destruction allocations need a separate ledger.
- Two D3D12 frames exceeded 50 ms on revisit. In trials 2 and 3 the first returning ready cell and a proxy submission coincided with frames 845 and 843. Extraction took 31.08 and 31.77 ms, with 2.43 and 2.49 ms in the streaming pump. Profile proxy decode, texture allocation, upload submission and view extraction separately before assigning causality.
- Each run contained 97–100 frames with no fully resident cell anywhere, including teleports and revisits. Partially activated entities can be present during those frames. This trace cannot certify collision readiness or continuous coverage.
- No NRI errors were logged in the six timing trials. Each D3D12 run logged one `CheckFeatureSupport(options22)` warning with result `0x80070057`. Validation ran separately in the backend tests.

## Measurement setup

Windows 11 Pro 10.0.26300, Core i5-13400 with 16 logical processors, 16 GB RAM, Samsung 970 EVO Plus NVMe and GeForce RTX 3070 with driver 32.0.16.1088. Trials ran sequentially with native swapchain presentation in a hidden window. The workload uses 1920 × 1080 High, fixed render scale 1, exposure 1, VSync off, a 60 Hz scripted time step, grid threshold 1,024, small-feature culling enabled, camera cuts at segment discontinuities and validation off. Host inventory was queried during the first D3D12 run. Cold start includes fixture generation and device initialization.

The fixture cooks 256 populated cells. Sixty-four contain 3,907 authored records, the other 192 contain 3,906. Each trial regenerates the dataset and reads local cells through the asynchronous world reader. It uses 512 landmarks, 15,872 skyline meshes, 246,016 small props and 737,600 repeated objects. These are repeated cube mesh records with hierarchy groups, without a separate foliage or terrain workload. A two-member Tier 0 group in the starting cell exercises the switch. A separate packaged fixture exercises Strict VFS. See the [traversal implementation](../../Tests/src/Test_M50WorldTrial.cpp).

The camera follows street, aerial, boundary, high-speed, teleport and revisit segments. Frame time is the wall-clock interval between successful presentation calls. CPU owner time includes preparation and submission before presentation. These intervals can overlap GPU work and must not be added together. The independent [CSV audit](../../scripts/report_m50_world.py) checked the full frame sequence, fixture counts, 256 cell hashes per trial, camera-route parity and nearest-rank percentiles. It also checked final reservation and transition counters.

## Other evidence

The [step report](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/verification.json) records each tested revision and test time. The step 30 validation fixture compared 109,512 masked pixels at the switch with silhouette IoU 1.0 on each backend. Mean absolute normalized RGB error was 0.00136707 on D3D12 and 0.00136710 on Vulkan. This result covers two adjacent solid-color surfaces and a mirrored transform. A representative mixed district and cross-backend PSNR remain open.

The [candidate export](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/integration.json) repeated the twelve expected process outcomes with identical world entries and save bytes. The [step 30 packaged player checks](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/packaged-player.json) exercised a 25-cell simulation fixture plus one static district, both render backends, atlas and cell corruption, save and fresh-process recovery. The [Editor trace](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/editor.csv) follows a pinned group through a rejected layer change and reload. The human review, gameplay safety deadlines and full compatibility comparison remain open.

For the earlier traversal, the [run manifest](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/traversal.json) records hashes, hardware and segment measurements. The [raw archive](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/traversal.zip) retains the frame CSVs, trial reports, cell hash tables and world manifests. Recreate the cell payloads with the test executable before running the independent file audit. Preliminary standalone probes run during compilation were excluded. The D3D12 exploratory probe used the legacy grid default. The recorded trials explicitly enabled both M50 options on both APIs. The acceptance limits were unchanged.
