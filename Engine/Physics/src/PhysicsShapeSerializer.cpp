#include <Kite/PhysicsShapeSerializer.hpp>
#include <Kite/KiteJoltMaterial.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/PhysicsMath.hpp>
#include <Kite/Log.hpp>

#include <Jolt/Core/StreamWrapper.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/DecoratedShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/ScaledShape.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>
#include <unordered_map>

namespace Kite {
    namespace {

        bool IsFiniteVec3Serial(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        const JPH::Shape* UnwrapDecoratedShape(const JPH::Shape* shape) {
            while (shape && shape->GetType() == JPH::EShapeType::Decorated) {
                shape = static_cast<const JPH::DecoratedShape*>(shape)->GetInnerShape();
            }
            return shape;
        }

    } // namespace

    uint32_t PhysicsShapeSerializer::GetExpectedJoltVersion() {
        return static_cast<uint32_t>((JPH_VERSION_MAJOR << 16u) | (JPH_VERSION_MINOR << 8u) | JPH_VERSION_PATCH);
    }

    uint32_t PhysicsShapeSerializer::GetExpectedJoltFeatures() {
        using JPH::uint64;
        return static_cast<uint32_t>(JPH_VERSION_FEATURES);
    }

    JPH::ShapeSettings::ShapeResult PhysicsShapeSerializer::BuildConvexHullResult(
        std::span<const glm::vec3> vertices,
        f32 maxConvexRadius,
        f32 hullTolerance,
        f32 density,
        const JPH::PhysicsMaterial* material) {
        JPH::Array<JPH::Vec3> pts;
        pts.reserve(vertices.size());
        glm::vec3 minB(1e30f), maxB(-1e30f);
        for (const glm::vec3& v : vertices) {
            if (!IsFiniteVec3Serial(v)) continue;
            pts.push_back(ToJolt(v));
            minB = glm::min(minB, v);
            maxB = glm::max(maxB, v);
        }
        if (pts.size() < 4) {
            JPH::ShapeSettings::ShapeResult err;
            err.SetError("ConvexHull requires at least 4 valid vertices");
            return err;
        }

        auto tryCreate = [&](const JPH::Array<JPH::Vec3>& candidates, float tol) {
            JPH::ConvexHullShapeSettings settings(candidates, maxConvexRadius, material);
            settings.mHullTolerance = std::max(1.0e-5f, tol);
            settings.SetDensity(density);
            return settings.Create();
        };

        JPH::ShapeSettings::ShapeResult res = tryCreate(pts, hullTolerance);
        if (!res.HasError()) {
            return res;
        }

        // Fallback for high-vertex meshes hitting cMaxPointsInHull (256): spatially quantize onto a bounded grid.
        const glm::vec3 extent = glm::max(maxB - minB, glm::vec3(1e-3f));
        const float diag = glm::length(extent);
        const size_t gridRes = 5;
        std::vector<bool> occupied(gridRes * gridRes * gridRes, false);
        JPH::Array<JPH::Vec3> decimated;
        decimated.reserve(gridRes * gridRes * gridRes);
        for (const glm::vec3& v : vertices) {
            if (!IsFiniteVec3Serial(v)) continue;
            const glm::vec3 u = glm::clamp((v - minB) / extent, glm::vec3(0.0f), glm::vec3(0.9999f));
            const size_t ix = static_cast<size_t>(u.x * static_cast<float>(gridRes));
            const size_t iy = static_cast<size_t>(u.y * static_cast<float>(gridRes));
            const size_t iz = static_cast<size_t>(u.z * static_cast<float>(gridRes));
            const size_t cell = (iz * gridRes + iy) * gridRes + ix;
            if (!occupied[cell]) {
                occupied[cell] = true;
                decimated.push_back(ToJolt(v));
            }
        }
        if (decimated.size() >= 4) {
            JPH::ShapeSettings::ShapeResult fallbackRes = tryCreate(decimated, std::max(hullTolerance, diag * 1.0e-3f));
            if (!fallbackRes.HasError()) {
                return fallbackRes;
            }
        }
        return res;
    }

    JPH::ShapeSettings::ShapeResult PhysicsShapeSerializer::BuildMeshResult(
        std::span<const glm::vec3> vertices,
        std::span<const u32> indices,
        const JPH::PhysicsMaterial* material,
        uint32_t* outValidTriangleCount,
        std::span<const u32> perTriangleSurfaceTagIds,
        uint32_t* outMaterialSlotCount) {
        if (outValidTriangleCount) *outValidTriangleCount = 0;
        if (outMaterialSlotCount) *outMaterialSlotCount = 0;
        if (vertices.size() < 3 || indices.size() < 3) {
            JPH::ShapeSettings::ShapeResult err;
            err.SetError("Mesh collider requires at least 3 vertices and 1 triangle");
            return err;
        }

        JPH::VertexList joltVerts;
        joltVerts.reserve(vertices.size());
        std::vector<bool> validVert(vertices.size(), false);
        for (size_t i = 0; i < vertices.size(); ++i) {
            const glm::vec3& v = vertices[i];
            if (IsFiniteVec3Serial(v)) {
                joltVerts.emplace_back(v.x, v.y, v.z);
                validVert[i] = true;
            } else {
                joltVerts.emplace_back(0.0f, 0.0f, 0.0f);
            }
        }

        JPH::PhysicsMaterialList materials;
        std::unordered_map<uint32_t, uint32_t> tagToMatIdx;
        PhysicsMaterial baseMatTemplate{};
        uint64_t baseAssetId = 0u;
        bool baseIsTrigger = false;
        uint32_t fallbackTagId = 0u;
        if (const auto* km = JPH::DynamicCast<KiteJoltMaterial>(material)) {
            baseMatTemplate.Friction = km->GetFriction();
            baseMatTemplate.Restitution = km->GetRestitution();
            baseMatTemplate.Density = km->GetDensity();
            baseMatTemplate.FrictionCombine = km->GetFrictionCombine();
            baseMatTemplate.RestitutionCombine = km->GetRestitutionCombine();
            baseAssetId = km->GetAssetID();
            baseIsTrigger = km->IsTrigger();
            fallbackTagId = km->GetSurfaceTagId();
        }
        const bool usePerTriTags = !perTriangleSurfaceTagIds.empty();
        auto resolveMaterialIndex = [&](uint32_t tagId) -> uint32_t {
            if (!usePerTriTags) return 0u;
            const auto it = tagToMatIdx.find(tagId);
            if (it != tagToMatIdx.end()) return it->second;
            const uint32_t idx = static_cast<uint32_t>(materials.size());
            PhysicsMaterial matCopy = baseMatTemplate;
            std::string tagName = SurfaceTagRegistry::Get().Resolve(tagId);
            if (tagName.empty()) tagName = (tagId == 0u) ? "Default" : ("SurfaceTag_" + std::to_string(tagId));
            matCopy.Name = tagName;
            matCopy.SurfaceTag = tagName;
            materials.emplace_back(new KiteJoltMaterial(matCopy, baseAssetId, tagId, baseIsTrigger));
            tagToMatIdx.emplace(tagId, idx);
            return idx;
        };
        if (!usePerTriTags && material) {
            materials.emplace_back(material);
        }

        JPH::IndexedTriangleList joltTris;
        joltTris.reserve(indices.size() / 3);
        for (size_t i = 0; i + 2 < indices.size(); i += 3) {
            const size_t triIdx = i / 3u;
            const u32 i0 = indices[i];
            const u32 i1 = indices[i + 1];
            const u32 i2 = indices[i + 2];
            if (i0 >= vertices.size() || i1 >= vertices.size() || i2 >= vertices.size()) continue;
            if (!validVert[i0] || !validVert[i1] || !validVert[i2]) continue;
            if (i0 == i1 || i1 == i2 || i0 == i2) continue;
            const glm::vec3 e1 = vertices[i1] - vertices[i0];
            const glm::vec3 e2 = vertices[i2] - vertices[i0];
            if (glm::length(glm::cross(e1, e2)) <= 1e-8f) continue;
            const uint32_t tagId = (triIdx < perTriangleSurfaceTagIds.size())
                ? perTriangleSurfaceTagIds[triIdx]
                : fallbackTagId;
            const uint32_t matIdx = resolveMaterialIndex(tagId);
            joltTris.emplace_back(i0, i1, i2, matIdx);
        }

        if (joltTris.empty()) {
            JPH::ShapeSettings::ShapeResult err;
            err.SetError("Mesh collider contains zero valid non-degenerate triangles");
            return err;
        }

        if (outValidTriangleCount) {
            *outValidTriangleCount = static_cast<uint32_t>(joltTris.size());
        }
        if (outMaterialSlotCount) {
            *outMaterialSlotCount = static_cast<uint32_t>(materials.size());
        }

        JPH::MeshShapeSettings meshSettings(std::move(joltVerts), std::move(joltTris), std::move(materials));
        return meshSettings.Create();
    }

    bool PhysicsShapeSerializer::CookShapeToKTDC(const ShapeDesc& shapeDesc,
                                                 std::span<const glm::vec3> vertices,
                                                 std::span<const u32> indices,
                                                 const SHA256Digest& productKey,
                                                 std::vector<uint8_t>& outBytes,
                                                 CookedPhysicsShapeMetaV1* outMeta,
                                                 std::string* outError,
                                                 std::span<const u32> perTriangleSurfaceTagIds) {
        outBytes.clear();
        if (outMeta) *outMeta = {};
        if (!PhysicsEngine::IsInitialized()) {
            PhysicsEngine::Init();
        }

        const ShapeDesc sanitized = PhysicsShapeCache::Sanitize(shapeDesc);
        if (sanitized.Kind != PhysicsShapeKind::ConvexHull && sanitized.Kind != PhysicsShapeKind::Mesh) {
            if (outError) *outError = "PhysicsShapeSerializer::CookShapeToKTDC only supports ConvexHull and Mesh shapes";
            return false;
        }

        JPH::RefConst<JPH::PhysicsMaterial> joltMaterial;
        uint32_t materialSlotCount = 0;
        if (sanitized.HasCustomMaterial || sanitized.IsTrigger || std::abs(sanitized.Density - 1000.0f) > 1e-4f) {
            std::string resolvedTag = SurfaceTagRegistry::Get().Resolve(sanitized.SurfaceTagId);
            if (resolvedTag.empty()) resolvedTag = "Default";
            PhysicsMaterial mat;
            mat.Name = resolvedTag;
            mat.SurfaceTag = resolvedTag;
            mat.Friction = sanitized.Friction;
            mat.Restitution = sanitized.Restitution;
            mat.Density = sanitized.Density;
            mat.FrictionCombine = sanitized.FrictionCombine;
            mat.RestitutionCombine = sanitized.RestitutionCombine;
            joltMaterial = new KiteJoltMaterial(mat, sanitized.MaterialAssetID, sanitized.SurfaceTagId, sanitized.IsTrigger);
            materialSlotCount = 1u;
        }

        uint32_t countOrTris = 0;
        JPH::ShapeSettings::ShapeResult innerRes;
        if (sanitized.Kind == PhysicsShapeKind::ConvexHull) {
            innerRes = BuildConvexHullResult(
                vertices,
                sanitized.MaxConvexRadius,
                sanitized.HullTolerance,
                sanitized.Density,
                joltMaterial.GetPtr());
            countOrTris = static_cast<uint32_t>(vertices.size());
        } else {
            innerRes = BuildMeshResult(
                vertices, indices, joltMaterial.GetPtr(), &countOrTris,
                perTriangleSurfaceTagIds, &materialSlotCount);
        }

        if (innerRes.HasError() || !innerRes.IsValid()) {
            if (outError) *outError = innerRes.HasError() ? innerRes.GetError().c_str() : "Failed creating Jolt physics shape";
            return false;
        }

        JPH::ShapeRefC targetShape = innerRes.Get();
        if (glm::any(glm::greaterThan(glm::abs(sanitized.Scale - glm::vec3(1.0f)), glm::vec3(1e-4f)))) {
            JPH::ScaledShapeSettings scaledSettings(targetShape.GetPtr(), ToJolt(sanitized.Scale));
            const JPH::ShapeSettings::ShapeResult scaledRes = scaledSettings.Create();
            if (scaledRes.HasError() || !scaledRes.IsValid()) {
                if (outError) *outError = scaledRes.HasError() ? scaledRes.GetError().c_str() : "Failed scaling cooked shape";
                return false;
            }
            targetShape = scaledRes.Get();
        }

        std::ostringstream oss(std::ios::binary);
        {
            JPH::StreamOutWrapper streamOut(oss);
            JPH::Shape::ShapeToIDMap shapeMap;
            JPH::Shape::MaterialToIDMap materialMap;
            targetShape->SaveWithChildren(streamOut, shapeMap, materialMap);
            if (streamOut.IsFailed()) {
                if (outError) *outError = "JPH::Shape::SaveWithChildren stream failure";
                return false;
            }
        }
        const std::string shapeBlob = oss.str();
        if (shapeBlob.empty()) {
            if (outError) *outError = "JPH::Shape::SaveWithChildren emitted empty byte stream";
            return false;
        }

        const JPH::AABox bounds = targetShape->GetLocalBounds();
        CookedPhysicsShapeMetaV1 meta;
        meta.MagicVersion = 1u;
        meta.JoltVersion = GetExpectedJoltVersion();
        meta.JoltFeatures = GetExpectedJoltFeatures();
        meta.ShapeKind = static_cast<uint32_t>(sanitized.Kind);
        meta.TriangleOrVertexCount = countOrTris;
        meta.BoundsMin[0] = bounds.mMin.GetX();
        meta.BoundsMin[1] = bounds.mMin.GetY();
        meta.BoundsMin[2] = bounds.mMin.GetZ();
        meta.BoundsMax[0] = bounds.mMax.GetX();
        meta.BoundsMax[1] = bounds.mMax.GetY();
        meta.BoundsMax[2] = bounds.mMax.GetZ();
        meta.MaterialSlotCount = materialSlotCount;
        meta.BinaryStreamMode = 1u;

        SectionedBinaryWriter::SectionInput metaSec;
        std::memcpy(metaSec.FourCC, kPhysicsMetaSection, 4);
        metaSec.SchemaVersion = kPhysicsCookedMetaSchemaVersion;
        metaSec.Flags = KTDC_SECTION_MANDATORY;
        metaSec.Data.resize(sizeof(meta));
        std::memcpy(metaSec.Data.data(), &meta, sizeof(meta));

        SectionedBinaryWriter::SectionInput shapeSec;
        std::memcpy(shapeSec.FourCC, kPhysicsShapeSection, 4);
        shapeSec.SchemaVersion = kPhysicsCookedShapeSchemaVersion;
        shapeSec.Flags = KTDC_SECTION_MANDATORY;
        shapeSec.Data.assign(
            reinterpret_cast<const uint8_t*>(shapeBlob.data()),
            reinterpret_cast<const uint8_t*>(shapeBlob.data()) + shapeBlob.size());

        std::vector<SectionedBinaryWriter::SectionInput> sections;
        sections.push_back(std::move(metaSec));
        sections.push_back(std::move(shapeSec));

        if (!SectionedBinaryWriter::Serialize(kPhysicsCookedDomain, productKey, sections, outBytes, 0u, outError)) {
            return false;
        }

        if (outMeta) *outMeta = meta;
        return true;
    }

    JPH::ShapeRefC PhysicsShapeSerializer::DeserializeShapeFromKTDC(std::span<const uint8_t> bytes,
                                                                    CookedPhysicsShapeMetaV1* outMeta,
                                                                    std::string* outError) {
        if (outMeta) *outMeta = {};
        if (!PhysicsEngine::IsInitialized()) {
            PhysicsEngine::Init();
        }
        if (bytes.empty()) {
            if (outError) *outError = "Cooked physics shape payload is empty";
            return nullptr;
        }

        SectionedBinaryReader reader;
        if (!reader.Parse(bytes, kPhysicsCookedDomain, outError)) {
            return nullptr;
        }
        if (!reader.ValidateMandatorySections(outError)) {
            return nullptr;
        }

        std::span<const uint8_t> metaPayload;
        const auto metaStatus = reader.ReadSection(
            kPhysicsMetaSection, kPhysicsCookedMetaSchemaVersion, metaPayload, outError);
        if (metaStatus != SectionedBinaryReader::SectionReadStatus::Ok ||
            metaPayload.size() != sizeof(CookedPhysicsShapeMetaV1)) {
            if (outError && outError->empty()) {
                *outError = "Cooked physics META section missing, wrong schema, or truncated";
            }
            return nullptr;
        }

        CookedPhysicsShapeMetaV1 meta{};
        std::memcpy(&meta, metaPayload.data(), sizeof(meta));
        if (meta.MagicVersion != 1u) {
            if (outError) *outError = "Unsupported cooked physics META MagicVersion";
            return nullptr;
        }
        if (meta.JoltVersion != GetExpectedJoltVersion() || meta.JoltFeatures != GetExpectedJoltFeatures()) {
            if (outError) *outError = "Cooked physics shape JoltVersion/features mismatch";
            return nullptr;
        }
        if (meta.ShapeKind != static_cast<uint32_t>(PhysicsShapeKind::ConvexHull) &&
            meta.ShapeKind != static_cast<uint32_t>(PhysicsShapeKind::Mesh)) {
            if (outError) *outError = "Unsupported cooked physics ShapeKind in META section";
            return nullptr;
        }

        std::span<const uint8_t> shapePayload;
        const auto shapeStatus = reader.ReadSection(
            kPhysicsShapeSection, kPhysicsCookedShapeSchemaVersion, shapePayload, outError);
        if (shapeStatus != SectionedBinaryReader::SectionReadStatus::Ok || shapePayload.empty()) {
            if (outError && outError->empty()) {
                *outError = "Cooked physics SHAP section missing or corrupt";
            }
            return nullptr;
        }

        std::istringstream iss(
            std::string(reinterpret_cast<const char*>(shapePayload.data()), shapePayload.size()),
            std::ios::binary);
        JPH::StreamInWrapper streamIn(iss);

        JPH::Shape::ShapeResult restored;
        if (meta.BinaryStreamMode == 1u) {
            JPH::Shape::IDToShapeMap shapeMap;
            JPH::Shape::IDToMaterialMap materialMap;
            restored = JPH::Shape::sRestoreWithChildren(streamIn, shapeMap, materialMap);
        } else if (meta.BinaryStreamMode == 0u) {
            restored = JPH::Shape::sRestoreFromBinaryState(streamIn);
        } else {
            if (outError) *outError = "Unsupported cooked physics BinaryStreamMode";
            return nullptr;
        }

        if (restored.HasError() || !restored.IsValid()) {
            if (outError) {
                *outError = restored.HasError() ? restored.GetError().c_str() : "Failed restoring Jolt shape from binary stream";
            }
            return nullptr;
        }

        JPH::ShapeRefC shapeRef = restored.Get();
        const JPH::Shape* leaf = UnwrapDecoratedShape(shapeRef.GetPtr());
        if (!leaf) {
            if (outError) *outError = "Restored cooked physics shape has no valid leaf shape";
            return nullptr;
        }
        if (meta.ShapeKind == static_cast<uint32_t>(PhysicsShapeKind::ConvexHull) &&
            leaf->GetSubType() != JPH::EShapeSubType::ConvexHull) {
            if (outError) *outError = "Cooked physics shape subtype mismatch (expected ConvexHull)";
            return nullptr;
        }
        if (meta.ShapeKind == static_cast<uint32_t>(PhysicsShapeKind::Mesh) &&
            leaf->GetSubType() != JPH::EShapeSubType::Mesh) {
            if (outError) *outError = "Cooked physics shape subtype mismatch (expected Mesh)";
            return nullptr;
        }

        if (outMeta) *outMeta = meta;
        return shapeRef;
    }

} // namespace Kite
