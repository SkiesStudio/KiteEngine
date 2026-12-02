#pragma once
#include <Kite/BuiltinMesh.hpp>
#include <cstdint>
#include <memory>
#include <string>

namespace Kite {
    class VertexArray;
    struct MeshInstance3D;
    struct KiteMeshSource;
    struct CollisionShape3D;

    uint64_t MeshSourceRevision(const KiteMeshSource& source);

    struct BuiltinMeshResources {
        std::shared_ptr<VertexArray> CubeMesh, SphereMesh, CylinderMesh, ConeMesh, PlaneMesh;
        std::shared_ptr<VertexArray> Get(BuiltinMeshId id) const;
    };

    std::string IdentifyBuiltinMesh(const std::shared_ptr<VertexArray>& mesh, const BuiltinMeshResources& resources);

    // Pure-CPU mesh identity/URI canonicalization (never initializes or touches GPU/RHI devices).
    bool CanonicalizeMeshAssetIdentity(MeshInstance3D& mesh, const BuiltinMeshResources* resources = nullptr);

    // Pure-CPU KiteMeshSource loader for physics colliders, cooker bounds, and mesh auto-fit.
    std::shared_ptr<const KiteMeshSource> ResolveMeshSourceCPU(MeshInstance3D& mesh);

    // Compute local AABB half-extents / radius / half-height from KiteMeshSource into CollisionShape3D.
    bool FitColliderToMeshSource(const KiteMeshSource& source, CollisionShape3D& outShape);
}
