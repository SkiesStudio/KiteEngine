#include <Axle/SceneInterpolation.hpp>

#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>

namespace Axle {
    namespace {
        bool IsFiniteMatrix(const glm::mat4& m) {
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    if (!std::isfinite(m[c][r])) return false;
                }
            }
            return true;
        }

        bool DecomposeMatrixTRS(const glm::mat4& mat,
                                glm::vec3& outTranslation,
                                glm::quat& outRotation,
                                glm::vec3& outScale) {
            if (!IsFiniteMatrix(mat)) return false;
            outTranslation = glm::vec3(mat[3]);
            const glm::vec3 col0(mat[0]);
            const glm::vec3 col1(mat[1]);
            const glm::vec3 col2(mat[2]);
            outScale = glm::vec3(glm::length(col0), glm::length(col1), glm::length(col2));
            if (outScale.x < 1e-6f || outScale.y < 1e-6f || outScale.z < 1e-6f) {
                return false;
            }
            glm::mat3 rotMat(col0 / outScale.x, col1 / outScale.y, col2 / outScale.z);
            if (glm::determinant(rotMat) < 0.0f) {
                outScale.x = -outScale.x;
                rotMat[0] = -rotMat[0];
            }
            outRotation = glm::normalize(glm::quat_cast(rotMat));
            return std::isfinite(outRotation.x) && std::isfinite(outRotation.y) &&
                   std::isfinite(outRotation.z) && std::isfinite(outRotation.w);
        }
        void ResetEntryToCurrent(SceneTransformHistory::Entry& entry,
                                 const glm::vec3& translation,
                                 const glm::quat& rotation,
                                 const glm::vec3& scale,
                                 const glm::mat4& worldMatrix,
                                 uint64_t tick,
                                 uint64_t continuityEpoch,
                                 entt::entity parent,
                                 bool validTRS,
                                 uint32_t nextCadence) {
            entry.PrevTranslation = translation;
            entry.PrevRotation = rotation;
            entry.PrevScale = scale;
            entry.PrevWorldMatrix = worldMatrix;
            entry.CurrTranslation = translation;
            entry.CurrRotation = rotation;
            entry.CurrScale = scale;
            entry.CurrWorldMatrix = worldMatrix;
            entry.PrevTick = tick;
            entry.CurrTick = tick;
            entry.ContinuityEpoch = continuityEpoch;
            entry.LastParent = parent;
            entry.LastCadenceTicks = nextCadence;
            entry.HasValidTRS = validTRS;
            entry.HasPair = false;
        }
    }

    void SceneTransformHistory::RecordCommittedTransform(entt::entity entity,
                                                         const glm::mat4& worldMatrix,
                                                         entt::entity parent,
                                                         uint64_t tick,
                                                         uint64_t continuityEpoch) {
        if (entity == entt::null) return;

        glm::vec3 translation(0.0f);
        glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
        glm::vec3 scale(1.0f);
        const bool validTRS = DecomposeMatrixTRS(worldMatrix, translation, rotation, scale);
        if (!validTRS && !IsFiniteMatrix(worldMatrix)) {
            Remove(entity);
            return;
        }

        const bool forceReset = m_PendingDiscontinuities.contains(entity);
        if (forceReset) m_PendingDiscontinuities.remove(entity);

        auto [it, inserted] = m_Entries.try_emplace(entity);
        Entry& entry = it->second;

        const bool canShift = !inserted && !forceReset &&
            entry.ContinuityEpoch == continuityEpoch &&
            entry.LastParent == parent &&
            entry.HasValidTRS && validTRS &&
            entry.CurrTick < tick;

        if (!canShift) {
            ResetEntryToCurrent(entry, translation, rotation, scale, worldMatrix,
                                tick, continuityEpoch, parent, validTRS, 0);
            return;
        }

        const uint64_t span = tick - entry.CurrTick;
        if (span > MaxInterpolationSpanTicks) {
            ResetEntryToCurrent(entry, translation, rotation, scale, worldMatrix,
                                tick, continuityEpoch, parent, validTRS, 0);
            return;
        }

        const uint32_t span32 = static_cast<uint32_t>(span);
        const bool cadenceMatch = (entry.LastCadenceTicks == 0) || (entry.LastCadenceTicks == span32);
        if (!cadenceMatch) {
            ResetEntryToCurrent(entry, translation, rotation, scale, worldMatrix,
                                tick, continuityEpoch, parent, validTRS, span32);
            return;
        }
        entry.LastCadenceTicks = span32;

        entry.PrevTranslation = entry.CurrTranslation;
        entry.PrevRotation = entry.CurrRotation;
        entry.PrevScale = entry.CurrScale;
        entry.PrevWorldMatrix = entry.CurrWorldMatrix;
        entry.PrevTick = entry.CurrTick;

        entry.CurrTranslation = translation;
        entry.CurrRotation = rotation;
        entry.CurrScale = scale;
        entry.CurrWorldMatrix = worldMatrix;
        entry.CurrTick = tick;
        entry.ContinuityEpoch = continuityEpoch;
        entry.LastParent = parent;
        entry.HasValidTRS = true;
        entry.HasPair = true;
    }

    void SceneTransformHistory::NotifyEntityDiscontinuity(entt::entity entity) {
        if (entity == entt::null) return;
        if (!m_PendingDiscontinuities.contains(entity)) m_PendingDiscontinuities.push(entity);
        const auto it = m_Entries.find(entity);
        if (it == m_Entries.end()) return;
        Entry& entry = it->second;
        entry.PrevTranslation = entry.CurrTranslation;
        entry.PrevRotation = entry.CurrRotation;
        entry.PrevScale = entry.CurrScale;
        entry.PrevWorldMatrix = entry.CurrWorldMatrix;
        entry.PrevTick = entry.CurrTick;
        entry.LastCadenceTicks = 0;
        entry.HasPair = false;
    }

    void SceneTransformHistory::Remove(entt::entity entity) {
        m_PendingDiscontinuities.remove(entity);
        m_Entries.erase(entity);
    }

    void SceneTransformHistory::Clear() {
        m_PendingDiscontinuities.clear();
        m_Entries.clear();
    }

    bool SceneTransformHistory::SampleWorldTransform(entt::entity entity,
                                                     uint64_t lastCommittedTick,
                                                     uint64_t continuityEpoch,
                                                     float alpha,
                                                     glm::mat4& outWorld,
                                                     glm::mat4* outPrevWorld,
                                                     bool* outHasPair) const {
        if (outHasPair) *outHasPair = false;
        const auto it = m_Entries.find(entity);
        if (it == m_Entries.end()) return false;

        const Entry& entry = it->second;
        const float clampedAlpha = std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 1.0f;

        if (!entry.HasPair || !entry.HasValidTRS ||
            entry.ContinuityEpoch != continuityEpoch || entry.CurrTick <= entry.PrevTick) {
            outWorld = entry.CurrWorldMatrix;
            if (outPrevWorld) *outPrevWorld = entry.CurrWorldMatrix;
            return true;
        }
        if (outHasPair) *outHasPair = true;

        const double span = static_cast<double>(entry.CurrTick - entry.PrevTick);
        const double tickOffset = (lastCommittedTick >= entry.CurrTick)
            ? static_cast<double>(lastCommittedTick - entry.CurrTick)
            : 0.0;
        const double fraction = std::clamp((tickOffset + static_cast<double>(clampedAlpha)) / span, 0.0, 1.0);
        const float u = static_cast<float>(fraction);

        if (outPrevWorld) *outPrevWorld = entry.PrevWorldMatrix;

        if (u <= 1e-5f) {
            outWorld = entry.PrevWorldMatrix;
            return true;
        }
        if (u >= 1.0f - 1e-5f) {
            outWorld = entry.CurrWorldMatrix;
            return true;
        }

        const glm::vec3 t = glm::mix(entry.PrevTranslation, entry.CurrTranslation, u);
        glm::quat r0 = entry.PrevRotation;
        glm::quat r1 = entry.CurrRotation;
        if (glm::dot(r0, r1) < 0.0f) r1 = -r1;
        const glm::quat r = glm::normalize(glm::slerp(r0, r1, u));
        const glm::vec3 s = glm::mix(entry.PrevScale, entry.CurrScale, u);
        outWorld = glm::translate(glm::mat4(1.0f), t) * glm::mat4_cast(r) * glm::scale(glm::mat4(1.0f), s);
        return true;
    }

}
