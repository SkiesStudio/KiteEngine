#pragma once

#include <cstdint>

namespace Kite {
    // Mirrors g_QueueCounts[16..31]. Counts are per DAG input (including submesh splits).
    struct GPUInstanceCounters {
        uint32_t GPUInstancesTested = 0;
        uint32_t CulledDistance = 0;
        uint32_t CulledMinScreenSize = 0;
        uint32_t CulledFrustum = 0;
        uint32_t Visible = 0;
        uint32_t AdmittedRoots = 0;
        uint32_t DeferredAttempts = 0;
        uint32_t Recovered = 0;
        uint32_t CulledHiZ = 0;
        uint32_t RetestOverflow = 0;
        uint32_t Compacted = 0;
        uint32_t SeedGroups = 0;
        uint32_t CulledFoliage = 0;
        uint32_t SeedThreads = 0;
        uint32_t QueueOverflow = 0;
        uint32_t DrawOverflow = 0;

        bool Reconciles() const {
            return GPUInstancesTested == Visible + CulledDistance + CulledMinScreenSize +
                CulledFrustum + CulledHiZ + CulledFoliage &&
                DeferredAttempts == RetestOverflow + Recovered + CulledHiZ;
        }
    };
    static_assert(sizeof(GPUInstanceCounters) == 64);

    struct GPUInstanceTelemetry {
        uint64_t ViewKey = 0, Frame = 0, Generation = 0;
        uint32_t Requested = 0, CapacityFallback = 0;
        GPUInstanceCounters Counters{};
        bool Valid = false;
    };
}
