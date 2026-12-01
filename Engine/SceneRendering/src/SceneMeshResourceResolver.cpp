#include <Kite/SceneMeshResourceResolver.hpp>
#include <Kite/Components.hpp>
#include <Kite/PrimitiveMesh.hpp>
#include <Kite/SceneRenderBridge.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/RHI/RHIDevice.hpp>

namespace Kite {
    std::shared_ptr<RHI::RHIMesh> CreateRHIMeshFromSource(const KiteMeshSource& source, const std::string& debugName) {
        const std::string effectiveName = !debugName.empty() ? debugName : source.Name;
        if (source.DerivedLODs.Levels.size() > 1u) {
            std::vector<RHI::RHIRawMeshLODInput> rawLODs;
            rawLODs.reserve(source.DerivedLODs.Levels.size());
            for (const auto& level : source.DerivedLODs.Levels) {
                if (level.Positions.empty() || level.Indices.empty()) break;
                RHI::RHIRawMeshLODInput input;
                input.Positions = level.Positions;
                input.Normals = level.Normals;
                input.UVs = level.UVs;
                input.Indices = level.Indices;
                input.RelativeError = level.RelativeError;
                input.ObjectSpaceError = level.ObjectSpaceError;
                rawLODs.push_back(std::move(input));
            }
            if (rawLODs.size() > 1u) {
                if (auto lodMesh = RHI::RHIMesh::CreateFromRawWithLODs(rawLODs, source.ColorPrimary, effectiveName);
                    lodMesh && lodMesh->IsValid()) {
                    return lodMesh;
                }
            }
        }
        return (source.Normals.size() == source.Vertices.size() && source.UVs.size() == source.Vertices.size())
            ? RHI::RHIMesh::CreateFromRaw(source.Vertices, source.Indices, source.Normals, source.UVs, source.ColorPrimary, effectiveName)
            : (source.UVs.size() == source.Vertices.size()
                ? RHI::RHIMesh::CreateFromRaw(source.Vertices, source.Indices, source.Normals, source.UVs, source.ColorPrimary, effectiveName)
                : RHI::RHIMesh::CreateFromKiteMesh(source.Vertices, source.Indices, source.ColorPrimary, effectiveName));
    }

    ArenaGeometryHandle AdmitKiteMeshSourceToArena(UnifiedGeometryArena& arena,
                                                   uint64_t assetKey,
                                                   const KiteMeshSource& source,
                                                   const std::shared_ptr<const RHI::RHIMeshView>& meshView,
                                                   RHI::RHICompletionToken prevToken,
                                                   RHI::RHICommandBuffer* activeCmd,
                                                   AssetAdmissionReport* outReport) {
        AssetGeometryAdmissionRequest req{};
        req.AssetKey = assetKey;
        req.AssetName = source.Name;
        req.FallbackMeshView = meshView;
        req.OptionalMeshlets = source.DerivedMeshlets.Empty() ? nullptr : &source.DerivedMeshlets;
        req.PreviousInFlightToken = prevToken;
        return arena.AdmitAssetGeneration(req, activeCmd, outReport);
    }

    bool ResolveMeshResources(MeshInstance3D& mesh, const BuiltinMeshResources* resources) {
        CanonicalizeMeshAssetIdentity(mesh, resources);
        const auto builtin = ParseBuiltinMesh(mesh.AssetPath);
        auto& device = RHI::RHIDevice::Get();
        if (device.GetBackend() == RHI::RHIType::Direct3D12 || device.GetBackend() == RHI::RHIType::Vulkan) {
            if (!device.CanCreateResources()) return false;
            if ((!mesh.RHIMeshAsset || !mesh.RHIMeshAsset->IsValid()) && mesh.Source) {
                mesh.RHIMeshAsset = CreateRHIMeshFromSource(*mesh.Source, mesh.Source->Name);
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
