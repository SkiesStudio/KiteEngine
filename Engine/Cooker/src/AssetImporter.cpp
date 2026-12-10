#include <Kite/AssetImporter.hpp>

namespace Kite {

    AssetImportResult AssetImporter::Import(const AssetImportRequest& request) {
        return ModelImporter::Import(request);
    }

} // namespace Kite
