#include <KiteTerrain/TerrainErosion.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>

namespace KiteTerrain {
namespace {

struct SplitMix64 {
    std::uint64_t State = 1ull;
    explicit SplitMix64(std::uint32_t seed) noexcept
        : State(static_cast<std::uint64_t>(seed) ^ 0x9E3779B97F4A7C15ull) {
        if (State == 0ull) State = 0x9E3779B97F4A7C15ull;
    }
    std::uint64_t NextU64() noexcept {
        std::uint64_t z = (State += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30u)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27u)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31u);
    }
    float NextFloat01() noexcept {
        return static_cast<float>(NextU64() >> 40u) * (1.0f / 16777216.0f);
    }
};

struct HeightGrad {
    float Height = 0.0f;
    float GradX = 0.0f;
    float GradZ = 0.0f;
};

inline HeightGrad SampleHeightAndGradient(const float* __restrict h,
                                            std::uint32_t w,
                                            std::uint32_t d,
                                            float invSpacing,
                                            float x,
                                            float z) noexcept {
    const std::uint32_t xi = std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(0.0f, x)), w - 2u);
    const std::uint32_t zi = std::min<std::uint32_t>(static_cast<std::uint32_t>(std::max(0.0f, z)), d - 2u);
    const float u = std::clamp(x - static_cast<float>(xi), 0.0f, 1.0f);
    const float v = std::clamp(z - static_cast<float>(zi), 0.0f, 1.0f);

    const std::size_t row0 = static_cast<std::size_t>(zi) * w + xi;
    const float h00 = h[row0];
    const float h10 = h[row0 + 1u];
    const float h01 = h[row0 + w];
    const float h11 = h[row0 + w + 1u];

    HeightGrad out{};
    out.GradX = ((h10 - h00) * (1.0f - v) + (h11 - h01) * v) * invSpacing;
    out.GradZ = ((h01 - h00) * (1.0f - u) + (h11 - h10) * u) * invSpacing;
    out.Height = h00 * (1.0f - u) * (1.0f - v) + h10 * u * (1.0f - v) + h01 * (1.0f - u) * v + h11 * u * v;
    return out;
}

std::vector<float> CaptureInputWithoutErosionLayers(const NativeTerrain& terrain) {
    const std::size_t vertCount = static_cast<std::size_t>(terrain.Width) * terrain.Depth;
    if (!terrain.LayerStack.Initialized || terrain.LayerStack.BaseHeights.size() != vertCount) {
        return terrain.Heights;
    }
    NativeTerrain temp{};
    temp.Width = terrain.Width;
    temp.Depth = terrain.Depth;
    temp.ChunkSize = terrain.ChunkSize;
    temp.SplatResolutionPerChunk = 1u;
    temp.Spacing = terrain.Spacing;
    temp.Heights = terrain.LayerStack.BaseHeights;
    temp.HoleQuads.assign(static_cast<std::size_t>(std::max(1u, terrain.Width - 1u)) * std::max(1u, terrain.Depth - 1u), 0u);
    temp.EnsureRuntimeStorage(false);
    temp.LayerStack.Initialized = true;
    temp.LayerStack.BaseHeights = terrain.LayerStack.BaseHeights;
    for (const auto& layer : terrain.LayerStack.EditLayers) {
        if (layer.Kind != TerrainEditLayerKind::Erosion) {
            temp.LayerStack.EditLayers.push_back(layer);
        }
    }
    temp.LayerStack.RecompositeAll(temp);
    return temp.Heights;
}

struct ErosionJobPayload {
    std::uint64_t SceneId = 0u;
    std::uint64_t EntityId = 0u;
    std::uint32_t Width = 0u;
    std::uint32_t Depth = 0u;
    float Spacing = 1.0f;
    std::vector<float> InputHeights;
    TerrainErosionParams Params{};
    TerrainErosionOutput Output{};
    bool Succeeded = false;
    TerrainErosion::ApplyCallbackFn Callback = nullptr;
};

} // namespace

bool TerrainErosion::RunDeterministicCPU(std::uint32_t width,
                                         std::uint32_t depth,
                                         float spacing,
                                         const std::vector<float>& inputHeights,
                                         const TerrainErosionParams& params,
                                         TerrainErosionOutput& outResult) {
    const std::size_t count = static_cast<std::size_t>(width) * depth;
    if (width < 3u || depth < 3u || inputHeights.size() != count || spacing <= 1e-5f) {
        return false;
    }

    std::vector<float> work = inputHeights;
    std::vector<float> flowAccum(count, 0.0f);
    std::vector<float> depositAccum(count, 0.0f);
    float* __restrict workPtr = work.data();
    const float* __restrict inPtr = inputHeights.data();
    float* __restrict flowPtr = flowAccum.data();
    float* __restrict depositPtr = depositAccum.data();
    const float invSpacing = 1.0f / std::max(1e-4f, spacing);

    const std::uint32_t radius = std::clamp(params.ErosionRadius, 1u, 4u);
    const std::int32_t rSigned = static_cast<std::int32_t>(radius);
    struct BrushOffset { std::int32_t DX; std::int32_t DZ; float Weight; };
    std::vector<BrushOffset> brush;
    float weightSum = 0.0f;
    for (std::int32_t dz = -rSigned; dz <= rSigned; ++dz) {
        for (std::int32_t dx = -rSigned; dx <= rSigned; ++dx) {
            const float dist = std::hypot(static_cast<float>(dx), static_cast<float>(dz));
            if (dist < static_cast<float>(radius)) {
                const float w = 1.0f - dist / static_cast<float>(radius);
                brush.push_back(BrushOffset{dx, dz, w});
                weightSum += w;
            }
        }
    }
    if (weightSum > 1e-6f) {
        for (auto& b : brush) b.Weight /= weightSum;
    }

    SplitMix64 rng(params.Seed);
    const std::uint32_t numDroplets = std::min(params.HydraulicDroplets, 250000u);
    const std::uint32_t maxSteps = std::min(params.MaxDropletSteps, 256u);
    const float maxX = static_cast<float>(width - 2u);
    const float maxZ = static_cast<float>(depth - 2u);

    for (std::uint32_t drop = 0u; drop < numDroplets; ++drop) {
        float posX = rng.NextFloat01() * maxX;
        float posZ = rng.NextFloat01() * maxZ;
        float dirX = 0.0f;
        float dirZ = 0.0f;
        float speed = 1.0f;
        float water = 1.0f;
        float sediment = 0.0f;

        for (std::uint32_t step = 0u; step < maxSteps; ++step) {
            const std::uint32_t nodeX = std::min<std::uint32_t>(static_cast<std::uint32_t>(posX), width - 2u);
            const std::uint32_t nodeZ = std::min<std::uint32_t>(static_cast<std::uint32_t>(posZ), depth - 2u);
            const float cellOffsetX = posX - static_cast<float>(nodeX);
            const float cellOffsetZ = posZ - static_cast<float>(nodeZ);

            const HeightGrad hg = SampleHeightAndGradient(workPtr, width, depth, invSpacing, posX, posZ);
            dirX = dirX * params.Inertia - hg.GradX * (1.0f - params.Inertia);
            dirZ = dirZ * params.Inertia - hg.GradZ * (1.0f - params.Inertia);
            const float len = std::hypot(dirX, dirZ);
            if (len > 1e-6f) {
                dirX /= len;
                dirZ /= len;
            } else {
                const float angle = rng.NextFloat01() * 6.2831853f;
                dirX = std::cos(angle);
                dirZ = std::sin(angle);
            }

            const float newPosX = posX + dirX;
            const float newPosZ = posZ + dirZ;
            if (newPosX < 0.0f || newPosX >= static_cast<float>(width - 1u) ||
                newPosZ < 0.0f || newPosZ >= static_cast<float>(depth - 1u)) {
                break;
            }

            const HeightGrad nextHg = SampleHeightAndGradient(workPtr, width, depth, invSpacing, newPosX, newPosZ);
            const float deltaH = nextHg.Height - hg.Height;
            const float sedimentCap = std::max(
                -deltaH * speed * water * params.SedimentCapacityFactor,
                params.MinSedimentCapacity);

            if (sediment > sedimentCap || deltaH > 0.0f) {
                const float amountToDeposit = (deltaH > 0.0f)
                    ? std::min(deltaH, sediment)
                    : (sediment - sedimentCap) * params.DepositSpeed;
                sediment -= amountToDeposit;

                const std::size_t i00 = static_cast<std::size_t>(nodeZ) * width + nodeX;
                const std::size_t i10 = i00 + 1u;
                const std::size_t i01 = i00 + width;
                const std::size_t i11 = i01 + 1u;
                const float w00 = (1.0f - cellOffsetX) * (1.0f - cellOffsetZ);
                const float w10 = cellOffsetX * (1.0f - cellOffsetZ);
                const float w01 = (1.0f - cellOffsetX) * cellOffsetZ;
                const float w11 = cellOffsetX * cellOffsetZ;

                workPtr[i00] += amountToDeposit * w00;
                workPtr[i10] += amountToDeposit * w10;
                workPtr[i01] += amountToDeposit * w01;
                workPtr[i11] += amountToDeposit * w11;

                depositPtr[i00] += amountToDeposit * w00;
                depositPtr[i10] += amountToDeposit * w10;
                depositPtr[i01] += amountToDeposit * w01;
                depositPtr[i11] += amountToDeposit * w11;
            } else {
                const float amountToErode = std::min(
                    (sedimentCap - sediment) * params.ErodeSpeed,
                    -deltaH);
                for (const auto& b : brush) {
                    const std::int32_t gx = static_cast<std::int32_t>(nodeX) + b.DX;
                    const std::int32_t gz = static_cast<std::int32_t>(nodeZ) + b.DZ;
                    if (gx < 0 || gz < 0 || gx >= static_cast<std::int32_t>(width) ||
                        gz >= static_cast<std::int32_t>(depth)) {
                        continue;
                    }
                    const std::size_t gIdx = static_cast<std::size_t>(gz) * width + static_cast<std::size_t>(gx);
                    const float deltaSediment = (workPtr[gIdx] - inPtr[gIdx] < -100.0f)
                        ? 0.0f
                        : amountToErode * b.Weight;
                    workPtr[gIdx] -= deltaSediment;
                    flowPtr[gIdx] += deltaSediment;
                    sediment += deltaSediment;
                }
            }

            speed = std::sqrt(std::max(0.01f, speed * speed + deltaH * params.Gravity));
            water *= (1.0f - params.EvaporateSpeed);
            posX = newPosX;
            posZ = newPosZ;
        }
    }

    // Deterministic talus-angle thermal weathering pass
    const float talusThreshold = std::tan(std::clamp(params.TalusAngleDeg, 5.0f, 80.0f) * (3.14159265f / 180.0f)) * spacing;
    const std::uint32_t thermalIters = std::min(params.ThermalIterations, 128u);
    std::vector<float> thermalDelta(count, 0.0f);
    constexpr std::int32_t kNbrX[4]{1, -1, 0, 0};
    constexpr std::int32_t kNbrZ[4]{0, 0, 1, -1};

    for (std::uint32_t iter = 0u; iter < thermalIters; ++iter) {
        std::fill(thermalDelta.begin(), thermalDelta.end(), 0.0f);
        for (std::uint32_t z = 1u; z + 1u < depth; ++z) {
            for (std::uint32_t x = 1u; x + 1u < width; ++x) {
                const std::size_t cIdx = static_cast<std::size_t>(z) * width + x;
                const float hc = work[cIdx];
                float totalExcess = 0.0f;
                float excess[4]{0.0f, 0.0f, 0.0f, 0.0f};
                float maxExcess = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    const std::size_t nIdx =
                        static_cast<std::size_t>(static_cast<std::int32_t>(z) + kNbrZ[k]) * width +
                        static_cast<std::size_t>(static_cast<std::int32_t>(x) + kNbrX[k]);
                    const float diff = hc - work[nIdx];
                    if (diff > talusThreshold) {
                        excess[k] = diff - talusThreshold;
                        totalExcess += excess[k];
                        maxExcess = std::max(maxExcess, excess[k]);
                    }
                }
                if (totalExcess > 1e-6f) {
                    const float move = params.ThermalRate * 0.5f * maxExcess;
                    thermalDelta[cIdx] -= move;
                    for (int k = 0; k < 4; ++k) {
                        if (excess[k] > 0.0f) {
                            const std::size_t nIdx =
                                static_cast<std::size_t>(static_cast<std::int32_t>(z) + kNbrZ[k]) * width +
                                static_cast<std::size_t>(static_cast<std::int32_t>(x) + kNbrX[k]);
                            const float frac = excess[k] / totalExcess;
                            const float moved = move * frac;
                            thermalDelta[nIdx] += moved;
                            depositAccum[nIdx] += moved * 0.25f;
                        }
                    }
                }
            }
        }
        for (std::size_t i = 0u; i < count; ++i) {
            work[i] += thermalDelta[i];
        }
    }

    outResult.Width = width;
    outResult.Depth = depth;
    outResult.HeightDeltas.resize(count);
    outResult.FlowMaskR8.resize(count);
    outResult.DepositionMaskR8.resize(count);

    float maxFlow = 1e-5f;
    float maxDeposit = 1e-5f;
    for (std::size_t i = 0u; i < count; ++i) {
        outResult.HeightDeltas[i] = work[i] - inputHeights[i];
        maxFlow = std::max(maxFlow, flowAccum[i]);
        maxDeposit = std::max(maxDeposit, depositAccum[i]);
    }
    for (std::size_t i = 0u; i < count; ++i) {
        const float nf = std::clamp(flowAccum[i] / maxFlow, 0.0f, 1.0f);
        const float nd = std::clamp(depositAccum[i] / maxDeposit, 0.0f, 1.0f);
        outResult.FlowMaskR8[i] = static_cast<std::uint8_t>(std::llround(nf * 255.0f));
        outResult.DepositionMaskR8[i] = static_cast<std::uint8_t>(std::llround(nd * 255.0f));
    }
    return true;
}

bool TerrainErosion::SubmitAsync(const Kite::SDK::RuntimeServices* services,
                                 std::uint64_t owner,
                                 NativeTerrain& terrain,
                                 const TerrainErosionParams& params,
                                 ApplyCallbackFn onCompleteMainThread) {
    if (!services || !services->SubmitJob || owner == 0u || terrain.SceneId == 0u ||
        terrain.EntityId == 0u || !terrain.Valid() || !onCompleteMainThread || terrain.ErosionPending) {
        return false;
    }

    terrain.EnsureRuntimeStorage(false);
    terrain.LayerStack.EnsureBaseCaptured(terrain);

    auto payload = std::make_unique<ErosionJobPayload>();
    payload->SceneId = terrain.SceneId;
    payload->EntityId = terrain.EntityId;
    payload->Width = terrain.Width;
    payload->Depth = terrain.Depth;
    payload->Spacing = terrain.Spacing;
    payload->InputHeights = CaptureInputWithoutErosionLayers(terrain);
    payload->Params = params;
    payload->Callback = onCompleteMainThread;

    if (payload->InputHeights.size() != static_cast<std::size_t>(terrain.Width) * terrain.Depth) {
        return false;
    }

    auto workFn = [](void* data) {
        auto* p = static_cast<ErosionJobPayload*>(data);
        if (!p) return;
        p->Succeeded = RunDeterministicCPU(p->Width, p->Depth, p->Spacing, p->InputHeights, p->Params, p->Output);
    };
    auto completeFn = [](void* data) {
        auto* p = static_cast<ErosionJobPayload*>(data);
        if (!p || !p->Callback) return;
        p->Callback(p->SceneId, p->EntityId, p->Succeeded ? p->Output : TerrainErosionOutput{});
    };
    auto destroyFn = [](void* data) {
        delete static_cast<ErosionJobPayload*>(data);
    };

    terrain.ErosionPending = true;
    ErosionJobPayload* rawPayload = payload.release();
    if (!services->SubmitJob(services->User, owner, terrain.SceneId, workFn, completeFn, rawPayload, destroyFn)) {
        terrain.ErosionPending = false;
        delete rawPayload;
        return false;
    }
    return true;
}

bool TerrainErosion::ApplyOutputToTerrain(NativeTerrain& terrain,
                                          const TerrainErosionOutput& output,
                                          float outLocalMin3[3],
                                          float outLocalMax3[3]) {
    terrain.ErosionPending = false;
    const std::size_t count = static_cast<std::size_t>(terrain.Width) * terrain.Depth;
    if (output.Width != terrain.Width || output.Depth != terrain.Depth ||
        output.HeightDeltas.size() != count || !terrain.Valid()) {
        return false;
    }

    terrain.EnsureRuntimeStorage(false);
    terrain.LayerStack.EnsureBaseCaptured(terrain);

    TerrainEditLayer* erosionLayer = nullptr;
    for (auto& l : terrain.LayerStack.EditLayers) {
        if (l.Kind == TerrainEditLayerKind::Erosion) {
            erosionLayer = &l;
            break;
        }
    }
    if (erosionLayer && erosionLayer->IsLocked()) {
        return false;
    }
    if (!erosionLayer) {
        const std::uint32_t id = terrain.LayerStack.CreateLayer(
            "Erosion",
            TerrainEditLayerKind::Erosion,
            TerrainLayerBlendMode::Add,
            1.0f,
            0u);
        erosionLayer = terrain.LayerStack.FindLayer(id);
    }
    if (!erosionLayer) return false;

    erosionLayer->BlendMode = TerrainLayerBlendMode::Add;
    erosionLayer->Opacity = 1.0f;
    erosionLayer->HeightTiles.clear();

    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::size_t tileVerts = static_cast<std::size_t>(terrain.ChunkSize) * terrain.ChunkSize;

    for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
        const std::uint32_t startZ = cz * step;
        const std::uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);
        for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const std::uint32_t startX = cx * step;
            const std::uint32_t endX = std::min(startX + step, terrain.Width - 1u);
            const std::uint32_t chunkIdx = cz * cxCount + cx;

            bool anyInChunk = false;
            for (std::uint32_t gz = startZ; gz <= endZ && !anyInChunk; ++gz) {
                for (std::uint32_t gx = startX; gx <= endX; ++gx) {
                    if (std::abs(output.HeightDeltas[static_cast<std::size_t>(gz) * terrain.Width + gx]) > 1e-6f) {
                        anyInChunk = true;
                        break;
                    }
                }
            }
            if (!anyInChunk) continue;

            TerrainChunkHeightTile& tile = erosionLayer->HeightTiles[chunkIdx];
            tile.ChunkIndex = chunkIdx;
            tile.Values.assign(tileVerts, 0.0f);
            tile.Masks.assign(tileVerts, 0u);
            for (std::uint32_t gz = startZ; gz <= endZ; ++gz) {
                const std::uint32_t lz = gz - startZ;
                for (std::uint32_t gx = startX; gx <= endX; ++gx) {
                    const std::uint32_t lx = gx - startX;
                    const std::size_t lIdx = static_cast<std::size_t>(lz) * terrain.ChunkSize + lx;
                    const float d = output.HeightDeltas[static_cast<std::size_t>(gz) * terrain.Width + gx];
                    tile.Values[lIdx] = d;
                    tile.Masks[lIdx] = 255u;
                }
            }
        }
    }

    terrain.ErosionFlowMask = output.FlowMaskR8;
    terrain.ErosionDepositionMask = output.DepositionMaskR8;
    terrain.LayerStack.RecompositeAll(terrain);

    outLocalMin3[0] = 0.0f;
    outLocalMin3[1] = terrain.Elevation + terrain.MinHeight;
    outLocalMin3[2] = 0.0f;
    outLocalMax3[0] = static_cast<float>(terrain.Width - 1u) * terrain.Spacing;
    outLocalMax3[1] = terrain.Elevation + terrain.MaxHeight;
    outLocalMax3[2] = static_cast<float>(terrain.Depth - 1u) * terrain.Spacing;
    return true;
}

} // namespace KiteTerrain
