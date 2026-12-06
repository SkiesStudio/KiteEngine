#include <Kite/PhysicsShapeCooker.hpp>
#include <Kite/PhysicsShapeSerializer.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>

#include <cmath>
#include <fstream>
#include <system_error>

namespace Kite {
    namespace {

        void HashFloatQuantized(SHA256Hasher& hasher, float value) {
            const float safe = std::isfinite(value) ? value : 0.0f;
            const int64_t q = static_cast<int64_t>(std::llround(static_cast<double>(safe) * 10000.0));
            hasher.UpdateU64(static_cast<uint64_t>(q));
        }

    } // namespace

    SHA256Digest PhysicsShapeCooker::ComputePhysicsShapeProductKey(uint64_t canonicalMeshUUID,
                                                                   const std::string& normalizedMeshPath,
                                                                   const SHA256Digest& meshSourceHash,
                                                                   const SHA256Digest& cookProfileHash,
                                                                   const PhysicsShapeCookRequest& request) {
        SHA256Hasher depsHasher;
        depsHasher.Update("KITE_PHYS_SHAPE_V1");
        depsHasher.UpdateU32(static_cast<uint32_t>(request.Kind));
        HashFloatQuantized(depsHasher, request.Scale.x);
        HashFloatQuantized(depsHasher, request.Scale.y);
        HashFloatQuantized(depsHasher, request.Scale.z);
        HashFloatQuantized(depsHasher, request.HullTolerance);
        HashFloatQuantized(depsHasher, request.MaxConvexRadius);
        depsHasher.UpdateU32(PhysicsShapeSerializer::GetExpectedJoltVersion());
        depsHasher.UpdateU32(PhysicsShapeSerializer::GetExpectedJoltFeatures());
        depsHasher.UpdateU32(kPhysicsCookedMetaSchemaVersion);
        depsHasher.UpdateU32(request.CookMaterialIntoShape ? 1u : 0u);
        if (request.CookMaterialIntoShape) {
            depsHasher.UpdateU64(request.MaterialAssetID);
            depsHasher.UpdateLengthFramed(request.Material.SurfaceTag);
            HashFloatQuantized(depsHasher, request.Material.Friction);
            HashFloatQuantized(depsHasher, request.Material.Restitution);
            HashFloatQuantized(depsHasher, request.Material.Density);
            depsHasher.UpdateU32(static_cast<uint32_t>(request.Material.FrictionCombine));
            depsHasher.UpdateU32(static_cast<uint32_t>(request.Material.RestitutionCombine));
        }
        if (!request.PerTriangleSurfaceTagIds.empty()) {
            depsHasher.Update("PER_TRI_TAGS");
            depsHasher.UpdateU32(static_cast<uint32_t>(request.PerTriangleSurfaceTagIds.size()));
            depsHasher.Update(
                request.PerTriangleSurfaceTagIds.data(),
                request.PerTriangleSurfaceTagIds.size() * sizeof(uint32_t));
        }

        DerivedProductKeyInput keyInput;
        keyInput.CanonicalAssetUUID = canonicalMeshUUID;
        keyInput.NormalizedPath = normalizedMeshPath;
        keyInput.SourceContentHash = meshSourceHash;
        keyInput.TransitiveDepsHash = depsHasher.Finalize();
        keyInput.CookProfileHash = cookProfileHash;
        keyInput.ProducerTag = (request.Kind == PhysicsShapeKind::ConvexHull)
            ? "PhysicsConvexHull_PHYS_V1"
            : "PhysicsMesh_PHYS_V1";
        keyInput.ProducerSchemaVersion = ProducerSchemaVersion;
        keyInput.ProducerToolVersion = PhysicsShapeSerializer::GetExpectedJoltVersion();
        return DerivedCacheStore::ComputeProductKey(keyInput);
    }

    PhysicsShapeCookResult PhysicsShapeCooker::CookShapeBinary(const KiteMeshSource& source,
                                                               const SHA256Digest& productKey,
                                                               const PhysicsShapeCookRequest& request) {
        PhysicsShapeCookResult res;
        if (request.Kind != PhysicsShapeKind::Mesh && request.Kind != PhysicsShapeKind::ConvexHull) {
            res.ErrorMessage = "PhysicsShapeCooker::CookShapeBinary only supports Mesh and ConvexHull shapes";
            return res;
        }
        if (source.Vertices.empty()) {
            res.ErrorMessage = "PhysicsShapeCooker: Mesh source '" + source.Name + "' has zero vertices";
            return res;
        }
        if (request.Kind == PhysicsShapeKind::Mesh && source.Indices.size() < 3) {
            res.ErrorMessage = "PhysicsShapeCooker: Mesh source '" + source.Name + "' requires triangle indices";
            return res;
        }

        ShapeDesc desc;
        desc.Kind = request.Kind;
        desc.Scale = request.Scale;
        desc.HullTolerance = request.HullTolerance;
        desc.MaxConvexRadius = request.MaxConvexRadius;
        desc.GeometryHash = BodyDesc::ComputeGeometryHash(source.Vertices, source.Indices);
        if (request.CookMaterialIntoShape) {
            desc.HasCustomMaterial = true;
            desc.MaterialAssetID = request.MaterialAssetID;
            desc.SurfaceTagId = SurfaceTagRegistry::Get().Register(request.Material.SurfaceTag);
            desc.Friction = request.Material.Friction;
            desc.Restitution = request.Material.Restitution;
            desc.Density = request.Material.Density;
            desc.FrictionCombine = request.Material.FrictionCombine;
            desc.RestitutionCombine = request.Material.RestitutionCombine;
        }

        CookedPhysicsShapeMetaV1 meta{};
        if (!PhysicsShapeSerializer::CookShapeToKTDC(
                desc,
                source.Vertices,
                source.Indices,
                productKey,
                res.CookedBytes,
                &meta,
                &res.ErrorMessage,
                request.PerTriangleSurfaceTagIds)) {
            return res;
        }

        res.Success = true;
        res.JoltVersion = meta.JoltVersion;
        res.JoltFeatures = meta.JoltFeatures;
        res.TriangleOrVertexCount = meta.TriangleOrVertexCount;
        res.BoundsMin = { meta.BoundsMin[0], meta.BoundsMin[1], meta.BoundsMin[2] };
        res.BoundsMax = { meta.BoundsMax[0], meta.BoundsMax[1], meta.BoundsMax[2] };
        res.MaterialSlotCount = meta.MaterialSlotCount;
        return res;
    }

    bool PhysicsShapeCooker::CookShapeToFile(const KiteMeshSource& source,
                                             const std::filesystem::path& outputPath,
                                             const SHA256Digest& productKey,
                                             const PhysicsShapeCookRequest& request,
                                             std::string* outError,
                                             PhysicsShapeCookResult* outResult) {
        PhysicsShapeCookResult cooked = CookShapeBinary(source, productKey, request);
        if (outResult) *outResult = cooked;
        if (!cooked.Success) {
            if (outError) *outError = cooked.ErrorMessage;
            return false;
        }

        std::error_code ec;
        if (!outputPath.parent_path().empty()) {
            std::filesystem::create_directories(outputPath.parent_path(), ec);
        }

        std::ofstream out(outputPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            if (outError) *outError = "Failed opening output physics blob path: " + PathToUtf8(outputPath);
            return false;
        }
        out.write(reinterpret_cast<const char*>(cooked.CookedBytes.data()),
                  static_cast<std::streamsize>(cooked.CookedBytes.size()));
        out.flush();
        if (!out.good()) {
            if (outError) *outError = "Failed writing cooked physics blob to: " + PathToUtf8(outputPath);
            return false;
        }
        return true;
    }

} // namespace Kite
