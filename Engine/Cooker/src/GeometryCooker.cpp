#include <Axle/GeometryCooker.hpp>

namespace Axle {

    uint32_t GeometryCooker::GetMeshOptimizerVersion() {
        return ::Axle::GetMeshOptimizerVersion();
    }

    const char* GeometryCooker::GetMeshOptimizerPinTag() {
        return ::Axle::GetMeshOptimizerPinTag();
    }

    GeometryCookResult GeometryCooker::BuildStaticMeshLODs(const AxleMeshSource& source,
                                                           const GeometryCookRequest& request) {
        GeometryCookResult result;
        StaticMeshLODBuildResult build = StaticMeshLODBuilder::Build(
            source, request.LODProfile, request.MaterialRanges, request.LockedVertexMask);
        result.Success = build.Success;
        result.MeshOptimizerVersion = build.Chain.MeshOptimizerVersion;
        result.LODChain = std::move(build.Chain);
        result.ErrorMessage = std::move(build.ErrorMessage);
        result.Diagnostics = std::move(build.Diagnostics);
        return result;
    }

} // namespace Axle
