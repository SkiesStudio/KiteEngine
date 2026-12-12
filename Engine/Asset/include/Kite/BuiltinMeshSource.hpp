#pragma once
#include <Kite/AssetSerializer.hpp>
#include <Kite/BuiltinMesh.hpp>
namespace Kite {
    KITE_API std::shared_ptr<const KiteMeshSource> BuildBuiltinMeshSourceCPU(BuiltinMeshId id);
}
