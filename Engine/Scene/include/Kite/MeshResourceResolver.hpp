#pragma once
#include <Kite/Export.hpp>
#include <Kite/BuiltinMesh.hpp>
#include <entt/entity/fwd.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <string>

namespace Kite {
    class Scene;
    struct MeshInstance3D;
    struct KiteMeshSource;
    struct CollisionShape3D;

    uint64_t MeshSourceRevision(const KiteMeshSource& source);

    // Pure-CPU mesh identity/URI canonicalization (never initializes or touches GPU/RHI devices).
    bool CanonicalizeMeshAssetIdentity(MeshInstance3D& mesh);

    // Pure-CPU KiteMeshSource loader for physics colliders, cooker bounds, and mesh auto-fit.
    KITE_API std::shared_ptr<const KiteMeshSource> ResolveMeshSourceCPU(MeshInstance3D& mesh);

    // Compute local AABB half-extents / radius / half-height from bounds or KiteMeshSource into CollisionShape3D.
    bool FitColliderToBounds(const glm::vec3& boundsMin, const glm::vec3& boundsMax, CollisionShape3D& outShape);
    KITE_API bool FitColliderToMeshSource(const KiteMeshSource& source, CollisionShape3D& outShape);
    KITE_API bool EntityHasMeshSourceInHierarchy(const Scene& scene, entt::entity entity);
    KITE_API bool FitColliderToEntityMeshBounds(Scene& scene, entt::entity entity, CollisionShape3D& outShape);
}
