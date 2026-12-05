# Milestone 29 — Cluster-DAG VSM & Compute Skeletal Nanite Scorecard

- **Source Geometry + Skeletal Working Set:** 10613120 source triangles (>= 10M gate)
- **Static Meshes:** 160 wave terrains (51,200 tris) + 80 tori (16,384 tris) + 60 arch domes (18,432 tris) = 300 Nanite CDAG v2 instances
- **Skeletal Rigs:** 4 opt-in Compute Skeletal Nanite rigs (`EnableNaniteDeformation = true`, 896 tris each) + 1 standard `space6` coexisting rig
- **Lights:** 1 shadow-casting Directional Sun (4 toroidal `16K` VSM clipmaps) + 3 shadow-casting Spot Lights + 1 shadow-casting Point Light (9 local VSM views) + 17 clustered fill Point Lights
- **Budgets:** VSM Physical Pool = `64 MB` (`4K x 4K` `R32_UINT`, 1,024 pages); Compute Skeletal Deformed Arena = `32 MB` (3-slot ring)
- **Validation Layer in Run:** Disabled (`--no-validation` timing run)
- **GPU Adapter:** `NVIDIA GeForce RTX 3070`

## 1. Frame Timing, Memory & VSM Cache Reuse Matrix

| Backend | Res | Route | Frames | CPU p50 (ms) | CPU p95 (ms) | GPU p50 (ms) | GPU p95 (ms) | VSM Cache Hit (%) | VSM Pages Peak | Skel Arena (KB) | Steady Mem Delta (B) | Status |
|---|---|---|---:|---:|---:|---:|---:|---:|---|---:|---:|---|
| Direct3D12 | 1080p | Full_M26_M29_VSM_Skeletal | 1000 | 120.707 | 128.651 | 36.504 | 39.191 | 98.386% | 1024/1024 (64.000 MB) | 201 | 0 | PASS |
| Direct3D12 | 1080p | M26_M23_CSM_Local | 20 | 109.523 | 111.040 | 21.930 | 36.332 | N/A | 0 | 0 | 0 | PASS |
| Direct3D12 | 1080p | CPUForward_Compat | 20 | 104.548 | 107.592 | 34.519 | 35.956 | N/A | 0 | 0 | 0 | PASS |
| Direct3D12 | 1440p | Full_M26_M29_VSM_Skeletal | 20 | 121.912 | 124.165 | 33.102 | 45.432 | 94.404% | 1024/1024 (64.000 MB) | 201 | 0 | PASS |
| Direct3D12 | 1440p | M26_M23_CSM_Local | 20 | 110.536 | 115.178 | 19.715 | 24.657 | N/A | 0 | 0 | 0 | PASS |
| Direct3D12 | 1440p | CPUForward_Compat | 20 | 105.389 | 107.149 | 41.790 | 46.003 | N/A | 0 | 0 | 0 | PASS |
| Vulkan | 1080p | Full_M26_M29_VSM_Skeletal | 1000 | 198.246 | 212.298 | 66.814 | 74.319 | 98.388% | 1024/1024 (64.000 MB) | 201 | 0 | PASS |
| Vulkan | 1080p | M26_M23_CSM_Local | 20 | 185.398 | 190.156 | 46.745 | 54.066 | N/A | 0 | 0 | 0 | PASS |
| Vulkan | 1080p | CPUForward_Compat | 20 | 183.763 | 191.254 | 58.336 | 81.184 | N/A | 0 | 0 | 0 | PASS |
| Vulkan | 1440p | Full_M26_M29_VSM_Skeletal | 20 | 198.208 | 202.839 | 57.260 | 69.699 | 94.404% | 1024/1024 (64.000 MB) | 201 | 0 | PASS |
| Vulkan | 1440p | M26_M23_CSM_Local | 20 | 188.072 | 193.013 | 38.588 | 52.163 | N/A | 0 | 0 | 0 | PASS |
| Vulkan | 1440p | CPUForward_Compat | 20 | 186.281 | 188.266 | 60.419 | 72.301 | N/A | 0 | 0 | 0 | PASS |

## 2. M29 VSM & Compute Skeletal Pass Breakdown (GPU p50 ms)

| Backend | Res | Route | ComputeSkinning (ms) | VSMMark (ms) | VSMDirtyPyr (ms) | VSMCull (ms) | VSMRaster (ms) | VSM Total (ms) | VisGeom (ms) | VisResolve+Light (ms) |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Direct3D12 | 1080p | Full_M26_M29_VSM_Skeletal | 0.206 | 0.897 | 0.063 | 3.312 | 12.173 | 16.445 | 2.494 | 4.340 |
| Direct3D12 | 1080p | M26_M23_CSM_Local | 0.255 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 3.367 | 3.409 |
| Direct3D12 | 1080p | CPUForward_Compat | 0.213 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 |
| Direct3D12 | 1440p | Full_M26_M29_VSM_Skeletal | 0.111 | 0.723 | 0.031 | 4.860 | 16.557 | 22.171 | 1.282 | 3.563 |
| Direct3D12 | 1440p | M26_M23_CSM_Local | 0.198 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 3.060 | 4.040 |
| Direct3D12 | 1440p | CPUForward_Compat | 0.211 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 |
| Vulkan | 1080p | Full_M26_M29_VSM_Skeletal | 0.325 | 1.150 | 0.105 | 6.320 | 23.125 | 30.700 | 5.025 | 7.615 |
| Vulkan | 1080p | M26_M23_CSM_Local | 0.453 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 7.423 | 5.111 |
| Vulkan | 1080p | CPUForward_Compat | 0.381 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 |
| Vulkan | 1440p | Full_M26_M29_VSM_Skeletal | 0.187 | 1.207 | 0.062 | 8.821 | 27.972 | 38.062 | 3.181 | 5.312 |
| Vulkan | 1440p | M26_M23_CSM_Local | 0.352 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 6.956 | 7.062 |
| Vulkan | 1440p | CPUForward_Compat | 0.330 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 | 0.000 |
