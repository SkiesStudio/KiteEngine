#include <Axle/SceneMeshResourceResolver.hpp>
#include <Axle/Components.hpp>
#include <Axle/PrimitiveMesh.hpp>
#include <Axle/SceneRenderBridge.hpp>
#include <Axle/RHIMeshRegistry.hpp>
#include <Axle/AssetSerializer.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/RHI/RHIDevice.hpp>

namespace Axle {
    bool ResolveMeshResources(MeshInstance3D& mesh, const BuiltinMeshResources* resources) {
        CanonicalizeMeshAssetIdentity(mesh, resources);
        const auto builtin = ParseBuiltinMesh(mesh.AssetPath);
        auto& device = RHI::RHIDevice::Get();
        if (device.GetBackend() == RHI::RHIType::Direct3D12 || device.GetBackend() == RHI::RHIType::Vulkan) {
            if (!device.CanCreateResources()) return false;
            if ((!mesh.RHIMeshAsset || !mesh.RHIMeshAsset->IsValid()) && mesh.Source) {
                const auto& source = *mesh.Source;
                mesh.RHIMeshAsset = source.Normals.size() == source.Vertices.size() && source.UVs.size() == source.Vertices.size()
                    ? RHI::RHIMesh::CreateFromRaw(source.Vertices, source.Indices, source.Normals, source.UVs, source.ColorPrimary, source.Name)
                    : RHI::RHIMesh::CreateFromAxleMesh(source.Vertices, source.Indices, source.ColorPrimary, source.Name);
                return mesh.RHIMeshAsset && mesh.RHIMeshAsset->IsValid();
            }
            if ((!mesh.RHIMeshAsset || !mesh.RHIMeshAsset->IsValid()) && !mesh.AssetPath.empty()) {
                mesh.RHIMeshAsset = RHIMeshRegistry::Get().GetOrCreateMesh(mesh.AssetPath);
            }
            return mesh.RHIMeshAsset && mesh.RHIMeshAsset->IsValid();
        }
        if (mesh.VAO) return true;
        if (!PrimitiveMesh::HasContext()) return false;
        if (mesh.Source) mesh.VAO = CreateVertexArrayFromMeshSource(*mesh.Source);
        else if (builtin) mesh.VAO = PrimitiveMesh::CreateBuiltin(*builtin);
        else if (!mesh.AssetPath.empty()) {
            const auto source = AssetSerializer::LoadMesh(FileSystem::ResolveAssetPath(mesh.AssetPath));
            if (source.Success) mesh.VAO = CreateVertexArrayFromMeshSource(source.SourceData);
        }
        return mesh.VAO != nullptr;
    }
}
