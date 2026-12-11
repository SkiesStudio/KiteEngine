#pragma once
#include <Kite/Export.hpp>
#include <ostream>
#include <string_view>
namespace Kite {
    struct MaterialComponent;
    // One authored material schema for Scene and both Assembly save/load paths.
    // GPU caches and transient diagnostics/generation IDs are never serialized.
    KITE_API void WriteMaterialComponent(std::ostream& stream,const MaterialComponent& material);
    KITE_API bool ReadMaterialComponentLine(MaterialComponent& material,std::string_view line);
}
