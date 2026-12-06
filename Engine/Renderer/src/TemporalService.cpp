#include <Kite/TemporalService.hpp>
#include <Kite/RenderContracts.hpp>

namespace Kite {

    void TemporalService::Reset(uint32_t) {
        m_ReadSlot = 0;
        m_WriteSlot = 1;
        m_HistoryValid = false;
        m_MotionValid = false;
        m_DisocclusionValid = false;
        m_CurrentJitter = {};
        m_PreviousJitter = {};
        m_PreviousViewProjection = glm::mat4(1.0f);
        m_PreviousUnjitteredViewProjection = glm::mat4(1.0f);
        m_PreviousViewOriginD = glm::dvec3(0.0);
        m_HasPreviousViewOrigin = false;
        m_CommittedFrameCount = 0;
    }

    TemporalHistorySelection TemporalService::Begin(uint8_t historyCount, const glm::vec2& currentJitter) {
        m_CurrentJitter = currentJitter;
        TemporalHistorySelection selection;
        selection.ReadSlot = m_ReadSlot;
        selection.WriteSlot = m_WriteSlot;
        selection.HistoryValid = historyCount >= 2 && m_HistoryValid;
        selection.MotionValid = selection.HistoryValid && m_MotionValid;
        selection.DisocclusionValid = selection.HistoryValid && m_DisocclusionValid;
        selection.CurrentJitter = m_CurrentJitter;
        selection.PreviousJitter = m_PreviousJitter;
        return selection;
    }

    void TemporalService::Commit(const glm::mat4& currentViewProjection, bool historyWritten,
                                 const std::optional<glm::mat4>& currentUnjitteredViewProjection,
                                 const glm::dvec3& currentViewOriginD) {
        if (!historyWritten) return;
        m_PreviousViewProjection = currentViewProjection;
        m_PreviousUnjitteredViewProjection = currentUnjitteredViewProjection.value_or(currentViewProjection);
        m_PreviousViewOriginD = currentViewOriginD;
        m_HasPreviousViewOrigin = true;
        m_PreviousJitter = m_CurrentJitter;
        m_HistoryValid = true;
        m_MotionValid = true;
        m_DisocclusionValid = true;
        const uint8_t oldRead = m_ReadSlot;
        m_ReadSlot = m_WriteSlot;
        m_WriteSlot = oldRead;
        ++m_CommittedFrameCount;
    }

    glm::mat4 TemporalService::GetRebasedPreviousViewProjection(const glm::dvec3& currentViewOriginD) const {
        if (!m_HasPreviousViewOrigin) {
            return m_PreviousViewProjection;
        }
        return LWCContract::RebaseViewProjectionForOriginShift(
            m_PreviousViewProjection, m_PreviousViewOriginD, currentViewOriginD);
    }

    glm::mat4 TemporalService::GetRebasedPreviousUnjitteredViewProjection(const glm::dvec3& currentViewOriginD) const {
        if (!m_HasPreviousViewOrigin) {
            return m_PreviousUnjitteredViewProjection;
        }
        return LWCContract::RebaseViewProjectionForOriginShift(
            m_PreviousUnjitteredViewProjection, m_PreviousViewOriginD, currentViewOriginD);
    }
}
