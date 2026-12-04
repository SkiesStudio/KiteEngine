#pragma once

#include <Kite/SceneSpatialGrid.hpp>
#include <array>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace Kite {
    class SceneData;

    enum class SimulationTier : uint8_t { Full, Near, Far, Dormant };
    enum class SimulationTierReason : uint8_t {
        NoPolicy, OptedOut, AuthoredPin, ProtectedWork, NoObserver, AuthoredOverride, Distance, Inactive, ExplicitWake
    };

    struct SimulationDecision {
        SimulationTier Tier = SimulationTier::Full;
        SimulationTierReason Reason = SimulationTierReason::NoPolicy;
        uint32_t IntervalTicks = 1;
        uint32_t MaxDeferralTicks = 0;
        int32_t Priority = 0;
        uint64_t SinceTick = 0;
        bool operator==(const SimulationDecision&) const = default;
    };

    struct SimulationScaleSettings {
        std::array<float, 3> DistanceThresholds{20.0f, 100.0f, 250.0f};
        float EnterHysteresis = 2.0f;
        float ExitHysteresis = 3.0f;
        uint32_t MinimumResidenceTicks = 3;
        uint32_t NearIntervalTicks = 2;
        uint32_t FarIntervalTicks = 30;
    };

    struct SimulationSignificanceStats {
        size_t ObserverCount = 0;
        size_t EvaluatedEntities = 0;
        size_t SweptWakeCount = 0;
    };

    class SceneSignificance {
    public:
        explicit SceneSignificance(SceneData& scene);
        ~SceneSignificance();
        SceneSignificance(const SceneSignificance&) = delete;
        SceneSignificance& operator=(const SceneSignificance&) = delete;

        bool SetSettings(const SimulationScaleSettings& settings);
        const SimulationScaleSettings& GetSettings() const { return m_Settings; }
        void MarkEntityChanged(entt::entity entity);
        void RequestWake(entt::entity entity);
        void ForgetEntity(entt::entity entity);
        void ResetSession();
        void BeginTick(const SceneSpatialGrid& grid, uint64_t tick, bool runtime);
        void CommitTick(const std::function<void(entt::entity, const SimulationDecision&)>& onChanged = {});
        SimulationDecision GetCommittedDecision(entt::entity entity) const;
        const SimulationSignificanceStats& GetStats() const { return m_Stats; }
        const std::vector<glm::vec3>& GetObserverPositions() const noexcept { return m_ObserverPositions; }

    private:
        void OnPolicyChanged(entt::registry&, entt::entity entity);
        void OnPolicyRemoved(entt::registry&, entt::entity entity);
        void LatchObservers(bool runtime);
        SimulationDecision Evaluate(entt::entity entity, const SimulationDecision& previous,
            uint64_t tick, bool runtime, bool isRebuild);

        SceneData& m_Scene;
        SimulationScaleSettings m_Settings;
        SimulationSignificanceStats m_Stats;
        std::unordered_map<entt::entity, SimulationDecision> m_Committed;
        std::vector<std::pair<entt::entity, SimulationDecision>> m_Pending;
        std::unordered_set<entt::entity> m_Changed;
        std::unordered_set<entt::entity> m_ForcedWake;
        std::unordered_set<entt::entity> m_SweptWake;
        std::unordered_set<entt::entity> m_ReevaluateNextTick;
        std::unordered_set<entt::entity> m_Candidates;
        entt::sparse_set m_Policies;
        entt::sparse_set m_InterestPoints;
        entt::sparse_set m_PreviousRelevant;
        entt::sparse_set m_ResidencePending;
        entt::sparse_set m_Pawns;
        entt::sparse_set m_Observers;
        std::vector<std::pair<entt::entity, glm::vec3>> m_ObserverEntries;
        std::vector<glm::vec3> m_ObserverPositions;
        std::unordered_map<entt::entity, glm::vec3> m_PreviousObserverPositions;
        std::vector<SpatialEntity> m_SpatialMatches;
        bool m_HadObservers = false;
        bool m_Rebuild = true;
    };
}
