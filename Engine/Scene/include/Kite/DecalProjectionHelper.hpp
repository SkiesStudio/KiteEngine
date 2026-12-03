#pragma once
#include <Kite/Export.hpp>

#include <Kite/DecalComponents.hpp>
#include <Kite/Entity.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <utility>

namespace Kite {

    struct ParticleEvent;
    struct PhysicsContactEvent;

    /**
     * @brief Computed world-space placement and orientation for a projected decal volume.
     */
    struct DecalSurfaceOrientation {
        glm::vec3 Translation{ 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 BoxExtents{ 1.0f, 1.0f, 1.0f };
        glm::vec3 ProjectionDirection{ 0.0f, 0.0f, -1.0f };
        glm::vec3 SurfaceNormal{ 0.0f, 0.0f, 1.0f };
        bool Valid = false;
    };

    /**
     * @brief Pure-CPU 3D wireframe OBB edges + local -Z projection arrow segments.
     */
    struct DecalWireframeGeometry {
        using LineSegment = std::pair<glm::vec3, glm::vec3>;

        std::array<glm::vec3, 8> Corners{};
        std::array<LineSegment, 12> BoxEdges{};
        LineSegment ProjectionShaft{};
        std::array<LineSegment, 4> ArrowHead{};
        glm::vec3 Center{ 0.0f };
        glm::vec3 ProjectionTip{ 0.0f, 0.0f, -0.75f };
        glm::vec3 ProjectionDirection{ 0.0f, 0.0f, -1.0f };
        bool Valid = false;
    };

    /**
     * @brief Pure-CPU helper aligning projected decal volumes to M20 collision/contact surface normals
     *        and generating world-space wireframe OBB + -Z projection gizmo geometry.
     */
    class DecalProjectionHelper {
    public:
        KITE_API static DecalSurfaceOrientation OrientToSurfaceHit(
            const glm::vec3& hitPos,
            const glm::vec3& hitNormal,
            const glm::vec3& halfExtents = glm::vec3(0.5f),
            float surfaceOffset = 0.0f,
            const glm::vec3& referenceUp = glm::vec3(0.0f, 1.0f, 0.0f),
            float tangentRollRadians = 0.0f);

        KITE_API static DecalSurfaceOrientation OrientFromParticleEvent(
            const ParticleEvent& event,
            const glm::vec3& halfExtents = glm::vec3(0.5f),
            float surfaceOffset = 0.0f,
            float tangentRollRadians = 0.0f);

        KITE_API static DecalSurfaceOrientation OrientFromPhysicsContact(
            const PhysicsContactEvent& contact,
            const glm::vec3& halfExtents = glm::vec3(0.5f),
            float surfaceOffset = 0.0f,
            float tangentRollRadians = 0.0f);

        KITE_API static bool ApplyToEntity(
            Entity entity,
            const glm::vec3& hitPos,
            const glm::vec3& hitNormal,
            const glm::vec3& halfExtents = glm::vec3(0.5f),
            float surfaceOffset = 0.0f,
            const glm::vec3& referenceUp = glm::vec3(0.0f, 1.0f, 0.0f),
            float tangentRollRadians = 0.0f);

        KITE_API static bool ApplyParticleCollisionEvent(
            Entity entity,
            const ParticleEvent& event,
            const glm::vec3& halfExtents = glm::vec3(0.5f),
            float surfaceOffset = 0.0f,
            float tangentRollRadians = 0.0f);

        KITE_API static DecalWireframeGeometry BuildWireframeOBBAndArrow(
            const glm::mat4& entityWorldTransform,
            const glm::vec3& boxExtents);
    };

} // namespace Kite
