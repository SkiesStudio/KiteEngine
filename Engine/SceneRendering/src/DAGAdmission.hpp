#pragma once

#include <Kite/ClusterDAGData.hpp>

namespace Kite::Detail {
    // Reserve before the first material is packed. Reserve the entire object's
    // submesh group even when later material eligibility removes some inputs.
    struct DAGAdmission {
        uint32_t Inputs, Queue, Draws;
        uint32_t Requested = 0, Fallback = 0;

        bool Reserve(uint32_t count, uint64_t hierarchyBytes, uint32_t indexCount) {
            Requested += count;
            const uint64_t discrete = (uint64_t(indexCount) + 62u) / 63u;
            const uint64_t nodes = hierarchyBytes / sizeof(GPUClusterDAGNode);
            const uint64_t draws = std::max({uint64_t{1}, discrete, nodes});
            // A node record is larger than a tri chunk. The byte bound covers
            // intermediate BVH nodes, CDAG chunk entries and leaves.
            const uint64_t queue = std::max(uint64_t{1}, nodes);
            if (!count || count > Inputs || draws > Draws / count || queue > Queue / count) {
                Fallback += count;
                return false;
            }
            Inputs -= count;
            Draws -= uint32_t(draws * count);
            Queue -= uint32_t(queue * count);
            return true;
        }
    };
}
