#pragma once
#include <Axle/MeshResourceResolver.hpp>
#include <Axle/UnifiedGeometryArena.hpp>
#include <Axle/RHI/RHIMesh.hpp>
#include <memory>
#include <string>

namespace Axle {
    struct AxleMeshSource;

    std::shared_ptr<RHI::RHIMesh> CreateRHIMeshFromSource(const AxleMeshSource& source, const std::string& debugName);

    ArenaGeometryHandle AdmitAxleMeshSourceToArena(UnifiedGeometryArena& arena,
                                                   uint64_t assetKey,
                                                   const AxleMeshSource& source,
                                                   const std::shared_ptr<const RHI::RHIMeshView>& meshView,
                                                   RHI::RHICompletionToken prevToken = {},
                                                   RHI::RHICommandBuffer* activeCmd = nullptr,
                                                   AssetAdmissionReport* outReport = nullptr);

    // Lazy GPU mesh resolution & upload (RHI RHIMesh or OpenGL VertexArray).
    bool ResolveMeshResources(MeshInstance3D& mesh, const BuiltinMeshResources* resources = nullptr);
}
