#include <Kite/DecalProjectionHelper.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/ParticleSystem.hpp>
#include <Kite/PhysicsContactCollector.hpp>
#include <Kite/Scene.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace Kite {
    namespace {
        bool IsFiniteVec3(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback, bool* outValid = nullptr) {
            if (!IsFiniteVec3(v)) {
                if (outValid) *outValid = false;
                return fallback;
            }
            const float len = glm::length(v);
            if (!std::isfinite(len) || len <= 1e-6f) {
                if (outValid) *outValid = false;
                return fallback;
            }
            if (outValid) *outValid = true;
            return v / len;
        }
    } // namespace

    DecalSurfaceOrientation DecalProjectionHelper::OrientToSurfaceHit(
        const glm::vec3& hitPos,
        const glm::vec3& hitNormal,
        const glm::vec3& halfExtents,
        float surfaceOffset,
        const glm::vec3& referenceUp,
        float tangentRollRadians) {
        DecalSurfaceOrientation result{};

        const bool posFinite = IsFiniteVec3(hitPos);
        const glm::vec3 safePos = posFinite ? hitPos : glm::vec3(0.0f);
        const float safeOffset = std::isfinite(surfaceOffset) ? surfaceOffset : 0.0f;
        const float safeRoll = std::isfinite(tangentRollRadians) ? tangentRollRadians : 0.0f;

        bool normalValid = false;
        const glm::vec3 normalDir = SafeNormalize(hitNormal, glm::vec3(0.0f, 1.0f, 0.0f), &normalValid);
        glm::vec3 upRef = SafeNormalize(referenceUp, glm::vec3(0.0f, 1.0f, 0.0f));
        if (std::abs(glm::dot(upRef, normalDir)) > 0.999f) {
            upRef = (std::abs(normalDir.z) < 0.9f)
                ? glm::vec3(0.0f, 0.0f, -1.0f)
                : glm::vec3(1.0f, 0.0f, 0.0f);
        }

        const glm::vec3 rightAxis = glm::normalize(glm::cross(upRef, normalDir));
        const glm::vec3 upAxis = glm::normalize(glm::cross(normalDir, rightAxis));
        const glm::mat3 basis(rightAxis, upAxis, normalDir);
        glm::quat rotation = glm::normalize(glm::quat_cast(basis));
        if (std::abs(safeRoll) > 1e-6f) {
            rotation = glm::normalize(glm::angleAxis(safeRoll, normalDir) * rotation);
        }

        glm::vec3 safeHalf{
            std::isfinite(halfExtents.x) ? std::abs(halfExtents.x) : 0.5f,
            std::isfinite(halfExtents.y) ? std::abs(halfExtents.y) : 0.5f,
            std::isfinite(halfExtents.z) ? std::abs(halfExtents.z) : 0.5f
        };
        safeHalf = glm::max(safeHalf, glm::vec3(0.005f));

        result.Translation = safePos + normalDir * safeOffset;
        result.Rotation = rotation;
        result.BoxExtents = safeHalf * 2.0f;
        result.ProjectionDirection = glm::normalize(rotation * glm::vec3(0.0f, 0.0f, -1.0f));
        result.SurfaceNormal = glm::normalize(rotation * glm::vec3(0.0f, 0.0f, 1.0f));
        result.Valid = posFinite && normalValid;
        return result;
    }

    DecalSurfaceOrientation DecalProjectionHelper::OrientFromParticleEvent(
        const ParticleEvent& event,
        const glm::vec3& halfExtents,
        float surfaceOffset,
        float tangentRollRadians) {
        return OrientToSurfaceHit(
            event.WorldPosition,
            event.WorldNormal,
            halfExtents,
            surfaceOffset,
            glm::vec3(0.0f, 1.0f, 0.0f),
            tangentRollRadians);
    }

    DecalSurfaceOrientation DecalProjectionHelper::OrientFromPhysicsContact(
        const PhysicsContactEvent& contact,
        const glm::vec3& halfExtents,
        float surfaceOffset,
        float tangentRollRadians) {
        return OrientToSurfaceHit(
            contact.ContactPoint,
            contact.ContactNormal,
            halfExtents,
            surfaceOffset,
            glm::vec3(0.0f, 1.0f, 0.0f),
            tangentRollRadians);
    }

    bool DecalProjectionHelper::ApplyToEntity(
        Entity entity,
        const glm::vec3& hitPos,
        const glm::vec3& hitNormal,
        const glm::vec3& halfExtents,
        float surfaceOffset,
        const glm::vec3& referenceUp,
        float tangentRollRadians) {
        if (!entity || !entity.HasComponent<TransformComponent>()) {
            return false;
        }
        const DecalSurfaceOrientation oriented = OrientToSurfaceHit(
            hitPos, hitNormal, halfExtents, surfaceOffset, referenceUp, tangentRollRadians);
        if (!oriented.Valid) {
            return false;
        }

        auto& tc = entity.GetComponent<TransformComponent>();
        Scene* scene = entity.GetScene();
        if (scene && entity.HasComponent<HierarchyComponent>()) {
            const auto& hc = entity.GetComponent<HierarchyComponent>();
            if (hc.InheritTransform && hc.Parent != entt::null && scene->GetRegistry().valid(hc.Parent)) {
                const glm::mat4 worldPose =
                    glm::translate(glm::mat4(1.0f), oriented.Translation) * glm::mat4_cast(oriented.Rotation);
                const glm::mat4 parentWorld = scene->GetWorldTransform(hc.Parent);
                const float det = glm::determinant(parentWorld);
                if (std::isfinite(det) && std::abs(det) > 1e-8f) {
                    const glm::mat4 localPose = glm::inverse(parentWorld) * worldPose;
                    tc.Translation = glm::vec3(localPose[3]);
                    const glm::vec3 lx = SafeNormalize(glm::vec3(localPose[0]), glm::vec3(1.0f, 0.0f, 0.0f));
                    const glm::vec3 ly = SafeNormalize(glm::vec3(localPose[1]), glm::vec3(0.0f, 1.0f, 0.0f));
                    const glm::vec3 lz = SafeNormalize(glm::vec3(localPose[2]), glm::vec3(0.0f, 0.0f, 1.0f));
                    tc.Rotation = glm::normalize(glm::quat_cast(glm::mat3(lx, ly, lz)));
                    tc.Scale = glm::vec3(1.0f);
                } else {
                    tc.Translation = oriented.Translation;
                    tc.Rotation = oriented.Rotation;
                    tc.Scale = glm::vec3(1.0f);
                }
            } else {
                tc.Translation = oriented.Translation;
                tc.Rotation = oriented.Rotation;
                tc.Scale = glm::vec3(1.0f);
            }
        } else {
            tc.Translation = oriented.Translation;
            tc.Rotation = oriented.Rotation;
            tc.Scale = glm::vec3(1.0f);
        }

        auto& decal = entity.HasComponent<DecalVolumeComponent>()
            ? entity.GetComponent<DecalVolumeComponent>()
            : entity.AddComponent<DecalVolumeComponent>();
        decal.BoxExtents = oriented.BoxExtents;
        SanitizeDecalVolumeComponent(decal);
        entity.RecomputeWorldTransform();
        return true;
    }

    bool DecalProjectionHelper::ApplyParticleCollisionEvent(
        Entity entity,
        const ParticleEvent& event,
        const glm::vec3& halfExtents,
        float surfaceOffset,
        float tangentRollRadians) {
        return ApplyToEntity(
            entity,
            event.WorldPosition,
            event.WorldNormal,
            halfExtents,
            surfaceOffset,
            glm::vec3(0.0f, 1.0f, 0.0f),
            tangentRollRadians);
    }

    DecalWireframeGeometry DecalProjectionHelper::BuildWireframeOBBAndArrow(
        const glm::mat4& entityWorldTransform,
        const glm::vec3& boxExtents) {
        DecalWireframeGeometry out{};

        const glm::vec3 cleanExtents{
            std::max(0.01f, std::isfinite(boxExtents.x) ? std::abs(boxExtents.x) : 1.0f),
            std::max(0.01f, std::isfinite(boxExtents.y) ? std::abs(boxExtents.y) : 1.0f),
            std::max(0.01f, std::isfinite(boxExtents.z) ? std::abs(boxExtents.z) : 1.0f)
        };
        const glm::mat4 scaledWorld = entityWorldTransform * glm::scale(glm::mat4(1.0f), cleanExtents);
        const float det = glm::determinant(scaledWorld);
        if (!std::isfinite(det) || std::abs(det) <= 1e-9f) {
            return out;
        }

        for (int i = 0; i < 8; ++i) {
            const float lx = (i & 1) ? 0.5f : -0.5f;
            const float ly = (i & 2) ? 0.5f : -0.5f;
            const float lz = (i & 4) ? 0.5f : -0.5f;
            out.Corners[static_cast<size_t>(i)] = glm::vec3(scaledWorld * glm::vec4(lx, ly, lz, 1.0f));
        }
        static constexpr int kEdges[12][2] = {
            {0, 1}, {2, 3}, {4, 5}, {6, 7},
            {0, 2}, {1, 3}, {4, 6}, {5, 7},
            {0, 4}, {1, 5}, {2, 6}, {3, 7}
        };
        for (size_t e = 0; e < 12; ++e) {
            out.BoxEdges[e] = {
                out.Corners[static_cast<size_t>(kEdges[e][0])],
                out.Corners[static_cast<size_t>(kEdges[e][1])]
            };
        }

        const glm::vec3 ax = SafeNormalize(glm::vec3(entityWorldTransform[0]), glm::vec3(1.0f, 0.0f, 0.0f));
        const glm::vec3 ay = SafeNormalize(glm::vec3(entityWorldTransform[1]), glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::vec3 az = SafeNormalize(glm::vec3(entityWorldTransform[2]), glm::vec3(0.0f, 0.0f, 1.0f));
        const glm::vec3 projDir = -az;
        const glm::vec3 center = glm::vec3(entityWorldTransform[3]);

        const float worldHalfZ = std::max(glm::length(glm::vec3(scaledWorld[2])) * 0.5f, 0.05f);
        const float arrowExtension = std::clamp(worldHalfZ * 0.5f, 0.15f, 0.65f);
        const float shaftLength = worldHalfZ + arrowExtension;
        const float headLength = std::clamp(shaftLength * 0.22f, 0.06f, 0.25f);
        const float headWidth = headLength * 0.55f;

        const glm::vec3 tip = center + projDir * shaftLength;
        const glm::vec3 headBase = tip - projDir * headLength;

        out.Center = center;
        out.ProjectionTip = tip;
        out.ProjectionDirection = projDir;
        out.ProjectionShaft = { center, tip };
        out.ArrowHead[0] = { tip, headBase + ax * headWidth };
        out.ArrowHead[1] = { tip, headBase - ax * headWidth };
        out.ArrowHead[2] = { tip, headBase + ay * headWidth };
        out.ArrowHead[3] = { tip, headBase - ay * headWidth };
        out.Valid = true;
        return out;
    }

} // namespace Kite
