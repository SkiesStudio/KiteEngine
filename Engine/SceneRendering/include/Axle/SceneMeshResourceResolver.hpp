#pragma once
#include <Axle/MeshResourceResolver.hpp>
#include <Axle/RHI/RHIMesh.hpp>
#include <memory>
#include <string>

namespace Axle {
    struct AxleMeshSource;

    std::shared_ptr<RHI::RHIMesh> CreateRHIMeshFromSource(const AxleMeshSource& source, const std::string& debugName);

    // Lazy GPU mesh resolution & upload (RHI RHIMesh or OpenGL VertexArray).
    bool ResolveMeshResources(MeshInstance3D& mesh, const BuiltinMeshResources* resources = nullptr);
}
