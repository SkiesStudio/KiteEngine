#pragma once

#include <Kite/GPUInstanceData.hpp>
#include <Kite/RenderWorld.hpp>
#include <cmath>
#include <vector>

namespace Kite::Detail {
    inline GPUInstanceCullMeta PackCullMeta(const RenderMeshInstance& mesh) {
        GPUInstanceCullMeta result;
        if (std::isfinite(mesh.MaxDrawDistance) && mesh.MaxDrawDistance > 0.0f)
            result.MaxDrawDistance = mesh.MaxDrawDistance;
        if (std::isfinite(mesh.MinScreenSizePx))
            result.MinScreenSizePx = mesh.MinScreenSizePx;
        result.CullFlags = (mesh.IsHLODProxy ? kGPUCullIsHLODProxy : 0u) |
                           (mesh.DisableHiZInstanceCull ? kGPUCullDisableHiZ : 0u) |
                           (mesh.DisableShadowDistanceCull ? kGPUCullDisableShadowDistance : 0u);
        return result;
    }

    // Each ring slot can lag the mirror by a different number of mutations.
    struct InstanceCullMirror {
        std::vector<GPUInstanceCullMeta> Records;
        std::vector<uint64_t> Changed;
        size_t NonNeutral = 0;

        void Resize(size_t count) {
            for (size_t i = count; i < Records.size(); ++i)
                if (Records[i] != GPUInstanceCullMeta{}) --NonNeutral;
            Records.resize(count);
            Changed.resize(count);
        }

        bool Set(size_t index, const GPUInstanceCullMeta& meta, uint64_t epoch) {
            if (index >= Records.size()) Resize(index + 1u);
            if (Records[index] == meta && Changed[index] != 0) return false;
            if (Records[index] != GPUInstanceCullMeta{}) --NonNeutral;
            if (meta != GPUInstanceCullMeta{}) ++NonNeutral;
            Records[index] = meta;
            Changed[index] = epoch;
            return true;
        }

        template<class Write>
        bool Upload(uint64_t syncedEpoch, Write write) const {
            if (Records.empty()) return true;
            if (!syncedEpoch) return write(0u, Records.data(), Records.size());
            for (size_t i = 0; i < Records.size();) {
                if (Changed[i] <= syncedEpoch) { ++i; continue; }
                const size_t start = i++;
                while (i < Records.size() && Changed[i] > syncedEpoch) ++i;
                if (!write(start, Records.data() + start, i - start)) return false;
            }
            return true;
        }
    };
}
