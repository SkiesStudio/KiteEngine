#include "VisibilityBufferScenePassInternal.hpp"

namespace Kite::Passes {

    bool VisibilityBufferScenePass::EnsureSceneCapacities(uint32_t instanceEstimate, uint32_t clusterBudget) {
        const uint32_t reqInstances = std::clamp(instanceEstimate, 8192u, kClusterDAGMaxInstances);
        const uint32_t reqClusters = std::clamp(clusterBudget, 32768u, kVisBufferMaxDrawRecords);

        if (!m_DAGSelector.EnsureCapacity(reqInstances, reqClusters)) {
            return false;
        }
        const uint32_t activeClusterCap = m_DAGSelector.GetMaxOutputClusters();
        if (!m_Pass.EnsureDrawRecordCapacity(activeClusterCap)) {
            return false;
        }
        for (auto& c : m_Cullers) {
            if (c.IsValid() && !c.EnsureCapacity(activeClusterCap, activeClusterCap)) {
                return false;
            }
        }
        for (auto& w : m_WPOCullers) {
            if (w.IsValid() && !w.EnsureCapacity(activeClusterCap, activeClusterCap)) {
                return false;
            }
        }
        for (auto& d : m_DeformedCullers) {
            if (d.IsValid() && !d.EnsureCapacity(activeClusterCap, activeClusterCap)) {
                return false;
            }
        }
        return true;
    }

} // namespace Kite::Passes
