#include <Axle/MeshResourceResolver.hpp>
#include <Axle/Components.hpp>
#include <Axle/AssetSerializer.hpp>

namespace Axle {
    uint64_t MeshSourceRevision(const AxleMeshSource& source) {
        uint64_t revision = 14695981039346656037ull;
        auto append = [&](const void* bytes, size_t count) {
            auto data = static_cast<const uint8_t*>(bytes);
            for (size_t i = 0; i < count; ++i) {
                revision ^= data[i];
                revision *= 1099511628211ull;
            }
        };
        append(source.Vertices.data(), source.Vertices.size() * sizeof(glm::vec3));
        append(source.Normals.data(), source.Normals.size() * sizeof(glm::vec3));
        append(source.UVs.data(), source.UVs.size() * sizeof(glm::vec2));
        append(source.Indices.data(), source.Indices.size() * sizeof(uint32_t));
        append(&source.ColorPrimary, sizeof(source.ColorPrimary));
        append(&source.ColorSecondary, sizeof(source.ColorSecondary));
        return revision;
    }

    std::shared_ptr<VertexArray> BuiltinMeshResources::Get(BuiltinMeshId id) const {
        switch (id) {
            case BuiltinMeshId::Cube: return CubeMesh;
            case BuiltinMeshId::Sphere: return SphereMesh;
            case BuiltinMeshId::Cylinder: return CylinderMesh;
            case BuiltinMeshId::Cone: return ConeMesh;
            case BuiltinMeshId::Plane: return PlaneMesh;
            default: return nullptr;
        }
    }

    std::string IdentifyBuiltinMesh(const std::shared_ptr<VertexArray>& mesh, const BuiltinMeshResources& resources) {
        if (mesh) {
            for (const auto& definition : BuiltinMeshes) {
                if (resources.Get(definition.Id) == mesh) return std::string(definition.URI);
            }
        }
        return {};
    }

    bool CanonicalizeMeshAssetIdentity(MeshInstance3D& mesh, const BuiltinMeshResources* resources) {
        const auto builtin = ParseBuiltinMesh(mesh.AssetPath);
        if (builtin) mesh.AssetPath = GetBuiltinMeshDefinition(*builtin)->URI;
        if (!mesh.VAO && builtin && resources) {
            mesh.VAO = resources->Get(*builtin);
        }
        return !mesh.AssetPath.empty() || mesh.Source || mesh.VAO || mesh.RHIMeshAsset;
    }
}
