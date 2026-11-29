#include <Axle/SceneSignificance.hpp>

#include <Axle/AnimationComponents.hpp>
#include <Axle/DataComponents.hpp>
#include <Axle/SceneData.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace Axle {
    namespace {
        void Insert(entt::sparse_set& set, entt::entity entity) {
            if (!set.contains(entity)) set.push(entity);
        }

        bool IsFinitePosition(const glm::vec3& position) {
            return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
        }
    }

    SceneSignificance::SceneSignificance(SceneData& scene) : m_Scene(scene) {
        auto& registry = m_Scene.GetRegistry();
        registry.on_construct<SimulationPolicyComponent>().connect<&SceneSignificance::OnPolicyChanged>(*this);
        registry.on_update<SimulationPolicyComponent>().connect<&SceneSignificance::OnPolicyChanged>(*this);
        registry.on_destroy<SimulationPolicyComponent>().connect<&SceneSignificance::OnPolicyRemoved>(*this);
    }

    SceneSignificance::~SceneSignificance() {
        auto& registry = m_Scene.GetRegistry();
        registry.on_construct<SimulationPolicyComponent>().disconnect<&SceneSignificance::OnPolicyChanged>(*this);
        registry.on_update<SimulationPolicyComponent>().disconnect<&SceneSignificance::OnPolicyChanged>(*this);
        registry.on_destroy<SimulationPolicyComponent>().disconnect<&SceneSignificance::OnPolicyRemoved>(*this);
    }

    bool SceneSignificance::SetSettings(const SimulationScaleSettings& settings) {
        const auto& [full, near, far] = settings.DistanceThresholds;
        if (!(full > 0.0f && near > full && far > near) ||
            !(settings.EnterHysteresis >= 0.0f && settings.EnterHysteresis < full) ||
            !(settings.ExitHysteresis >= 0.0f) || !std::isfinite(far + settings.ExitHysteresis) ||
            settings.NearIntervalTicks == 0 || settings.FarIntervalTicks < settings.NearIntervalTicks) return false;
        m_Settings = settings;
        m_Rebuild = true;
        return true;
    }

    void SceneSignificance::OnPolicyChanged(entt::registry&, entt::entity entity) {
        m_Changed.insert(entity);
    }

    void SceneSignificance::OnPolicyRemoved(entt::registry&, entt::entity entity) {
        m_Policies.remove(entity);
        m_InterestPoints.remove(entity);
        m_ForcedWake.erase(entity);
        m_SweptWake.erase(entity);
        m_ReevaluateNextTick.erase(entity);
        m_Changed.insert(entity);
    }

    void SceneSignificance::MarkEntityChanged(entt::entity entity) {
        if (m_Scene.GetRegistry().all_of<SimulationPolicyComponent>(entity)) m_Changed.insert(entity);
    }

    void SceneSignificance::RequestWake(entt::entity entity) {
        if (!m_Scene.GetRegistry().valid(entity)) return;
        m_ForcedWake.insert(entity);
        m_Changed.insert(entity);
    }

    void SceneSignificance::ForgetEntity(entt::entity entity) {
        m_Committed.erase(entity);
        m_Changed.erase(entity);
        m_ForcedWake.erase(entity);
        m_SweptWake.erase(entity);
        m_ReevaluateNextTick.erase(entity);
        m_Policies.remove(entity);
        m_InterestPoints.remove(entity);
        m_PreviousRelevant.remove(entity);
        m_ResidencePending.remove(entity);
        m_Pawns.remove(entity);
        m_PreviousObserverPositions.erase(entity);
    }

    void SceneSignificance::ResetSession() {
        m_Committed.clear();
        m_Pending.clear();
        m_ForcedWake.clear();
        m_SweptWake.clear();
        m_ReevaluateNextTick.clear();
        m_PreviousRelevant.clear();
        m_ResidencePending.clear();
        m_Candidates.clear();
        m_Pawns.clear();
        m_Observers.clear();
        m_ObserverEntries.clear();
        m_ObserverPositions.clear();
        m_PreviousObserverPositions.clear();
        m_HadObservers = false;
        m_Rebuild = true;
        m_Stats = {};
    }

    void SceneSignificance::LatchObservers(bool runtime) {
        const auto& registry = m_Scene.GetRegistry();
        for (auto pawn : m_Pawns) {
            if (registry.all_of<SimulationPolicyComponent>(pawn)) m_Candidates.insert(pawn);
        }
        m_Pawns.clear();
        m_Observers.clear();
        m_ObserverEntries.clear();
        m_ObserverPositions.clear();
        const auto addObserver = [&](entt::entity entity) {
            if (entity == entt::null || m_Observers.contains(entity) ||
                !IsEntityActive(registry, entity, runtime)) return;
            const auto* transform = registry.try_get<TransformComponent>(entity);
            if (!transform) return;
            const auto position = glm::vec3(transform->WorldMatrix[3]);
            if (!IsFinitePosition(position)) return;
            m_Observers.push(entity);
            m_ObserverEntries.emplace_back(entity, position);
            m_ObserverPositions.push_back(position);
        };
        for (auto [controller, control] : registry.view<const PlayerControllerComponent>().each()) {
            if (!IsEntityActive(registry, controller, runtime)) continue;
            const auto pawn = m_Scene.FindEntityHandleByUUID(control.PossessedPawnUUID);
            if (pawn == entt::null || !IsEntityActive(registry, pawn, runtime)) continue;
            Insert(m_Pawns, pawn);
            if (registry.all_of<SimulationPolicyComponent>(pawn)) m_Candidates.insert(pawn);
            addObserver(pawn);
        }
        for (auto point : m_InterestPoints) addObserver(point);
    }

    void SceneSignificance::BeginTick(const SceneSpatialGrid& grid, uint64_t tick, bool runtime) {
        const auto& registry = m_Scene.GetRegistry();
        m_Pending.clear();
        m_Candidates.clear();
        m_SweptWake.clear();
        m_Stats.SweptWakeCount = 0;

        for (auto entity : m_ReevaluateNextTick) {
            if (registry.valid(entity)) m_Candidates.insert(entity);
        }
        m_ReevaluateNextTick.clear();

        for (auto entity : m_Changed) {
            if (!registry.valid(entity)) {
                m_Committed.erase(entity);
                continue;
            }
            m_Candidates.insert(entity);
            if (const auto* policy = registry.try_get<SimulationPolicyComponent>(entity)) {
                Insert(m_Policies, entity);
                if (policy->InterestPoint) Insert(m_InterestPoints, entity);
                else m_InterestPoints.remove(entity);
            }
        }
        m_Changed.clear();
        LatchObservers(runtime);
        m_Stats.ObserverCount = m_ObserverPositions.size();

        const bool hasObservers = !m_ObserverPositions.empty();
        const bool isRebuild = m_Rebuild || hasObservers != m_HadObservers;
        if (isRebuild) {
            for (auto entity : m_Policies) m_Candidates.insert(entity);
            m_Rebuild = false;
            m_HadObservers = hasObservers;
        }
        for (auto entity : m_PreviousRelevant) m_Candidates.insert(entity);
        m_PreviousRelevant.clear();
        for (auto entity : m_ResidencePending) m_Candidates.insert(entity);
        m_ResidencePending.clear();

        const float queryRadius = m_Settings.DistanceThresholds.back() + m_Settings.ExitHysteresis;
        for (const auto& observer : m_ObserverPositions) {
            grid.QueryRadius(observer, queryRadius, m_SpatialMatches);
            for (const auto& match : m_SpatialMatches) {
                if (!m_Policies.contains(match.Handle)) continue;
                m_Candidates.insert(match.Handle);
                Insert(m_PreviousRelevant, match.Handle);
            }
        }

        // Sweep fast observer motion across dormant regions so fly-throughs cannot skip wake.
        for (const auto& [observerEntity, currPos] : m_ObserverEntries) {
            const auto prevIt = m_PreviousObserverPositions.find(observerEntity);
            if (prevIt == m_PreviousObserverPositions.end()) continue;
            const glm::vec3 delta = currPos - prevIt->second;
            if (glm::dot(delta, delta) <= 1e-6f) continue;
            grid.QuerySegmentRadius(prevIt->second, currPos, queryRadius, m_SpatialMatches);
            for (const auto& match : m_SpatialMatches) {
                if (!m_Policies.contains(match.Handle)) continue;
                if (GetCommittedDecision(match.Handle).Tier != SimulationTier::Dormant) continue;
                m_Candidates.insert(match.Handle);
                Insert(m_PreviousRelevant, match.Handle);
                m_SweptWake.insert(match.Handle);
            }
        }

        m_Stats.SweptWakeCount = m_SweptWake.size();
        m_Stats.EvaluatedEntities = m_Candidates.size();
        for (auto entity : m_Candidates) {
            const auto previous = GetCommittedDecision(entity);
            const auto next = Evaluate(entity, previous, tick, runtime, isRebuild);
            if (next != previous) m_Pending.emplace_back(entity, next);
        }
    }

    SimulationDecision SceneSignificance::Evaluate(entt::entity entity, const SimulationDecision& previous,
        uint64_t tick, bool runtime, bool isRebuild) {
        const auto& registry = m_Scene.GetRegistry();
        const auto* policy = registry.try_get<SimulationPolicyComponent>(entity);
        if (!policy) return {};
        SimulationDecision next;
        next.MaxDeferralTicks = policy->MaxDeferralTicks;
        next.Priority = policy->Priority;
        const auto* animator = registry.try_get<AnimatorComponent>(entity);
        const auto* socket = registry.try_get<BoneSocketComponent>(entity);
        const auto* transform = registry.try_get<TransformComponent>(entity);
        const bool isForcedOrSweptWake = m_ForcedWake.contains(entity) || m_SweptWake.contains(entity);
        if (!IsEntityActive(registry, entity, runtime)) {
            next.Reason = SimulationTierReason::Inactive;
            next.IntervalTicks = 0;
        } else if (!policy->OptIn) {
            next.Reason = SimulationTierReason::OptedOut;
        } else if (isForcedOrSweptWake) {
            next.Reason = SimulationTierReason::ExplicitWake;
            next.Tier = SimulationTier::Full;
        } else if (policy->PinnedFullRate || !policy->AllowThrottle) {
            next.Reason = SimulationTierReason::AuthoredPin;
        } else if (m_Pawns.contains(entity) || (animator && (animator->ApplyRootMotion || animator->RequiresPrePhysicsPose)) ||
            (socket && socket->Enabled)) {
            next.Reason = SimulationTierReason::ProtectedWork;
        } else if (m_ObserverPositions.empty() || !transform || !IsFinitePosition(glm::vec3(transform->WorldMatrix[3]))) {
            next.Reason = SimulationTierReason::NoObserver;
        } else if (policy->TierOverride > SimulationTierOverride::Automatic &&
            policy->TierOverride <= SimulationTierOverride::Dormant) {
            next.Reason = SimulationTierReason::AuthoredOverride;
            next.Tier = static_cast<SimulationTier>(static_cast<uint8_t>(policy->TierOverride) - 1);
        } else {
            next.Reason = SimulationTierReason::Distance;
            const glm::dvec3 position(transform->WorldMatrix[3]);
            double squaredDistance = std::numeric_limits<double>::infinity();
            for (const auto& observer : m_ObserverPositions) {
                const auto delta = glm::dvec3(observer) - position;
                squaredDistance = std::min(squaredDistance, glm::dot(delta, delta));
            }
            const double distance = std::sqrt(squaredDistance);
            const auto& thresholds = m_Settings.DistanceThresholds;
            size_t tier = 0;
            if (previous.Reason == SimulationTierReason::Distance && !isRebuild) {
                tier = static_cast<size_t>(previous.Tier);
                while (tier < thresholds.size() && distance >= thresholds[tier] + m_Settings.ExitHysteresis) ++tier;
                while (tier > 0 && distance < thresholds[tier - 1] - m_Settings.EnterHysteresis) --tier;
            } else {
                while (tier < thresholds.size() && distance >= thresholds[tier]) ++tier;
            }
            if (!policy->AllowDormancy) tier = std::min(tier, static_cast<size_t>(SimulationTier::Far));
            next.Tier = static_cast<SimulationTier>(tier);
            if (!isRebuild && previous.Reason == SimulationTierReason::Distance && next.Tier != previous.Tier &&
                tick - previous.SinceTick < m_Settings.MinimumResidenceTicks) {
                next.Tier = previous.Tier;
                Insert(m_ResidencePending, entity);
            }
        }
        if (next.Tier == SimulationTier::Dormant && !policy->AllowDormancy) next.Tier = SimulationTier::Far;
        switch (next.Tier) {
            case SimulationTier::Near: next.IntervalTicks = m_Settings.NearIntervalTicks; break;
            case SimulationTier::Far: next.IntervalTicks = m_Settings.FarIntervalTicks; break;
            case SimulationTier::Dormant: next.IntervalTicks = 0; break;
            case SimulationTier::Full: break;
        }
        next.SinceTick = previous.SinceTick && previous.Tier == next.Tier && previous.Reason == next.Reason
            ? previous.SinceTick : tick;
        return next;
    }

    void SceneSignificance::CommitTick(
        const std::function<void(entt::entity, const SimulationDecision&)>& onChanged) {
        const auto& registry = m_Scene.GetRegistry();
        for (const auto& [entity, decision] : m_Pending) {
            if (decision.Reason == SimulationTierReason::NoPolicy || !registry.valid(entity)) {
                m_Committed.erase(entity);
            } else {
                m_Committed.insert_or_assign(entity, decision);
            }
            if (onChanged) onChanged(entity, decision);
        }
        for (auto entity : m_ForcedWake) {
            if (registry.valid(entity)) m_ReevaluateNextTick.insert(entity);
        }
        for (auto entity : m_SweptWake) {
            if (registry.valid(entity)) m_ReevaluateNextTick.insert(entity);
        }
        m_ForcedWake.clear();
        m_SweptWake.clear();
        m_Pending.clear();

        m_PreviousObserverPositions.clear();
        for (const auto& [entity, pos] : m_ObserverEntries) {
            m_PreviousObserverPositions.emplace(entity, pos);
        }
    }

    SimulationDecision SceneSignificance::GetCommittedDecision(entt::entity entity) const {
        const auto entry = m_Committed.find(entity);
        return entry == m_Committed.end() ? SimulationDecision{} : entry->second;
    }
}
