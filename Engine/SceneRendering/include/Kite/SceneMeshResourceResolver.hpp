#pragma once
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <memory>
#include <string>

namespace Kite {
    struct KiteMeshSource;

    std::shared_ptr<RHI::RHIMesh> CreateRHIMeshFromSource(const KiteMeshSource& source, const std::string& debugName);

    ArenaGeometryHandle AdmitKiteMeshSourceToArena(UnifiedGeometryArena& arena,
                                                   uint64_t assetKey,
                                                   const KiteMeshSource& source,
                                                   const std::shared_ptr<const RHI::RHIMeshView>& meshView,
                                                   RHI::RHICompletionToken prevToken = {},
                                                   RHI::RHICommandBuffer* activeCmd = nullptr,
                                                   AssetAdmissionReport* outReport = nullptr);

    // Lazy GPU mesh resolution & upload (RHI RHIMesh or OpenGL VertexArray).
    bool ResolveMeshResources(MeshInstance3D& mesh, const BuiltinMeshResources* resources = nullptr);
}
