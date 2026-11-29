#pragma once
#include <Axle/MeshResourceResolver.hpp>

namespace Axle {
    // Lazy GPU mesh resolution & upload (RHI RHIMesh or OpenGL VertexArray).
    bool ResolveMeshResources(MeshInstance3D& mesh, const BuiltinMeshResources* resources = nullptr);
}
