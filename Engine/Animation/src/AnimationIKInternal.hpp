#pragma once

#include <Kite/Skeleton.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

namespace Kite::AnimationIKDetail {

    inline bool IsFiniteVec3(const glm::vec3& v) noexcept {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    inline bool IsFiniteQuat(const glm::quat& q) noexcept {
        return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
    }

    inline glm::quat SafeNormalizeQuat(const glm::quat& q) noexcept {
        const float lenSq = glm::dot(q, q);
        if (!std::isfinite(lenSq) || lenSq < 1e-12f) {
            return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        }
        return q * (1.0f / std::sqrt(lenSq));
    }

    inline glm::quat SafeFromToRotation(const glm::vec3& fromDir, const glm::vec3& toDir) noexcept {
        const float lenFrom = glm::length(fromDir);
        const float lenTo = glm::length(toDir);
        if (!std::isfinite(lenFrom) || !std::isfinite(lenTo) || lenFrom < 1e-6f || lenTo < 1e-6f) {
            return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        }
        const glm::vec3 u = fromDir / lenFrom;
        const glm::vec3 v = toDir / lenTo;
        const float cosTheta = std::clamp(glm::dot(u, v), -1.0f, 1.0f);
        if (cosTheta > 1.0f - 1e-6f) {
            return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        }
        if (cosTheta < -1.0f + 1e-6f) {
            glm::vec3 ortho = glm::cross(glm::vec3(1.0f, 0.0f, 0.0f), u);
            if (glm::dot(ortho, ortho) < 1e-6f) {
                ortho = glm::cross(glm::vec3(0.0f, 0.0f, 1.0f), u);
            }
            return glm::angleAxis(3.14159265358979323846f, glm::normalize(ortho));
        }
        const glm::vec3 axis = glm::cross(u, v);
        return SafeNormalizeQuat(glm::quat(1.0f + cosTheta, axis.x, axis.y, axis.z));
    }

    inline glm::quat ExtractMatrixRotationOrFallback(const glm::mat4& m, const glm::quat& fallback) noexcept {
        glm::mat3 basis(m);
        for (int c = 0; c < 3; ++c) {
            const float l = glm::length(basis[c]);
            if (!std::isfinite(l) || l < 1e-6f) return fallback;
            basis[c] /= l;
        }
        if (glm::dot(basis[0], glm::cross(basis[1], basis[2])) < 0.0f) {
            basis[0] = -basis[0];
        }
        const glm::quat q = SafeNormalizeQuat(glm::quat_cast(basis));
        return IsFiniteQuat(q) ? q : fallback;
    }

    inline glm::vec3 ProjectOrthogonal(const glm::vec3& vec, const glm::vec3& unitAxis, const glm::vec3& fallbackPerp) noexcept {
        glm::vec3 perp = vec - glm::dot(vec, unitAxis) * unitAxis;
        if (!IsFiniteVec3(perp) || glm::dot(perp, perp) < 1e-8f) {
            perp = fallbackPerp - glm::dot(fallbackPerp, unitAxis) * unitAxis;
            if (!IsFiniteVec3(perp) || glm::dot(perp, perp) < 1e-8f) {
                const glm::vec3 seed = (std::abs(unitAxis.x) < 0.9f)
                    ? glm::vec3(1.0f, 0.0f, 0.0f)
                    : glm::vec3(0.0f, 1.0f, 0.0f);
                perp = glm::cross(unitAxis, seed);
            }
        }
        return glm::normalize(perp);
    }

} // namespace Kite::AnimationIKDetail
