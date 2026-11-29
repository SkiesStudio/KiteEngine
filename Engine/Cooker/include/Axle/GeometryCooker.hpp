#pragma once

#include <Axle/StaticMeshLOD.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Axle {

    struct GeometryCookRequest {
        StaticMeshLODProfile LODProfile{};
        std::vector<StaticMeshMaterialRange> MaterialRanges;
        std::vector<uint8_t> LockedVertexMask;
    };

    struct GeometryCookResult {
        bool Success = false;
        uint32_t ProducerSchemaVersion = kStaticMeshLODSchemaVersion;
        uint32_t MeshOptimizerVersion = 0;
        StaticMeshLODChain LODChain;
        std::string ErrorMessage;
        std::vector<std::string> Diagnostics;
    };

    // Shared offline/import derived-geometry builder backed by pinned ThirdParty/meshoptimizer.
    class GeometryCooker {
    public:
        static constexpr uint32_t ProducerSchemaVersion = kStaticMeshLODSchemaVersion;

        static uint32_t GetMeshOptimizerVersion();
        static const char* GetMeshOptimizerPinTag();

        static GeometryCookResult BuildStaticMeshLODs(const AxleMeshSource& source,
                                                      const GeometryCookRequest& request = {});
    };

} // namespace Axle
