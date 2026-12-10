#pragma once

#include <Kite/ModelImporter.hpp>

namespace Kite {

    using AssetImportRequest = ModelImportRequest;
    using AssetImportResult = ModelImportResult;

    class AssetImporter {
    public:
        static AssetImportResult Import(const AssetImportRequest& request);
    };

} // namespace Kite
