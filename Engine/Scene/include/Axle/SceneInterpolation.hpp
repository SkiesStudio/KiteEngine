#pragma once

#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <unordered_map>

namespace Axle {

    class SceneTransformHistory {
    public:
        static constexpr uint64_t MaxInterpolationSpanTicks = 64;

        void RecordCommittedTransform(entt::entity entity,
                                      const glm::mat4& worldMatrix,
                                      entt::entity parent,
                                      uint64_t tick,
                                      uint64_t continuityEpoch);

        void NotifyEntityDiscontinuity(entt::entity entity);
        void Remove(entt::entity entity);
        void Clear();

        bool SampleWorldTransform(entt::entity entity,
                                  uint64_t lastCommittedTick,
                                  uint64_t continuityEpoch,
                                  float alpha,
                                  glm::mat4& outWorld,
                                  glm::mat4* outPrevWorld = nullptr,
                                  bool* outHasPair = nullptr) const;

        size_t GetTrackedEntityCount() const { return m_Entries.size(); }

        struct Entry {
            glm::vec3 PrevTranslation{ 0.0f };
            glm::quat PrevRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
            glm::vec3 PrevScale{ 1.0f };
            glm::mat4 PrevWorldMatrix{ 1.0f };

            glm::vec3 CurrTranslation{ 0.0f };
            glm::quat CurrRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
            glm::vec3 CurrScale{ 1.0f };
            glm::mat4 CurrWorldMatrix{ 1.0f };

            uint64_t PrevTick = 0;
            uint64_t CurrTick = 0;
            uint64_t ContinuityEpoch = 0;
            entt::entity LastParent = entt::null;
            uint32_t LastCadenceTicks = 0;
            bool HasValidTRS = false;
            bool HasPair = false;
        };

    private:
        std::unordered_map<entt::entity, Entry> m_Entries;
        entt::sparse_set m_PendingDiscontinuities;
    };

}
