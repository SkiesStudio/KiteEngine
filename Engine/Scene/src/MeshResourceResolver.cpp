#include <Kite/MeshResourceResolver.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/BuiltinMeshSource.hpp>
#include <Kite/Components.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/Scene.hpp>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace Kite {
    uint64_t MeshSourceRevision(const KiteMeshSource& source) {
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

    bool CanonicalizeMeshAssetIdentity(MeshInstance3D& mesh) {
        const auto builtin = ParseBuiltinMesh(mesh.AssetPath);
        if (builtin) mesh.AssetPath = GetBuiltinMeshDefinition(*builtin)->URI;
        return !mesh.AssetPath.empty() || mesh.Source || mesh.RHIMeshAsset;
    }

    std::shared_ptr<const KiteMeshSource> ResolveMeshSourceCPU(MeshInstance3D& mesh) {
        if (mesh.Source && !mesh.Source->Vertices.empty()) {
            return mesh.Source;
        }
        if (mesh.AssetPath.empty()) {
            return nullptr;
        }

        if (const auto builtin = ParseBuiltinMesh(mesh.AssetPath)) {
            mesh.AssetPath = GetBuiltinMeshDefinition(*builtin)->URI;
            mesh.Source = BuildBuiltinMeshSourceCPU(*builtin);
            return mesh.Source;
        }

        std::filesystem::path resolved = FileSystem::ResolveAssetPath(PathFromUtf8(mesh.AssetPath));
        if (!FileSystem::Exists(resolved) && !AssetManager::GetAssetDirectory().empty()) {
            const std::filesystem::path candidate = AssetManager::GetAssetDirectory() / PathFromUtf8(mesh.AssetPath);
            if (FileSystem::Exists(candidate)) {
                resolved = candidate;
            }
        }
        if (!FileSystem::Exists(resolved)) {
            return nullptr;
        }

        KiteLoadedMesh loaded = AssetSerializer::LoadMesh(resolved);
        if (loaded.Success && !loaded.SourceData.Vertices.empty()) {
            mesh.Source = std::make_shared<const KiteMeshSource>(std::move(loaded.SourceData));
            return mesh.Source;
        }

        KiteLoadedPackage pkg = AssetSerializer::LoadPackage(resolved);
        if (pkg.Success && !pkg.Parts.empty()) {
            auto merged = std::make_shared<KiteMeshSource>();
            merged->Name = pkg.Name;
            merged->BoundingSize = pkg.BoundingSize;
            merged->HalfExtent = pkg.HalfExtent;
            for (const auto& part : pkg.Parts) {
                const auto& partSrc = part.LoadedMesh.SourceData;
                if (partSrc.Vertices.empty()) continue;
                const glm::mat4 partM =
                    glm::translate(glm::mat4(1.0f), part.LocalTranslation) *
                    glm::mat4_cast(part.LocalRotation) *
                    glm::scale(glm::mat4(1.0f), part.LocalScale);
                const u32 baseVert = static_cast<u32>(merged->Vertices.size());
                merged->Vertices.reserve(merged->Vertices.size() + partSrc.Vertices.size());
                for (const glm::vec3& v : partSrc.Vertices) {
                    merged->Vertices.emplace_back(glm::vec3(partM * glm::vec4(v, 1.0f)));
                }
                merged->Indices.reserve(merged->Indices.size() + partSrc.Indices.size());
                for (const u32 idx : partSrc.Indices) {
                    merged->Indices.push_back(baseVert + idx);
                }
            }
            if (!merged->Vertices.empty() && !merged->Indices.empty()) {
                mesh.Source = merged;
                return mesh.Source;
            }
        }
        return nullptr;
    }

    bool FitColliderToBounds(const glm::vec3& minB, const glm::vec3& maxB, CollisionShape3D& outShape) {
        if (!std::isfinite(minB.x) || !std::isfinite(minB.y) || !std::isfinite(minB.z) ||
            !std::isfinite(maxB.x) || !std::isfinite(maxB.y) || !std::isfinite(maxB.z) ||
            minB.x > maxB.x || minB.y > maxB.y || minB.z > maxB.z) {
            return false;
        }

        const glm::vec3 center = 0.5f * (minB + maxB);
        const glm::vec3 halfExt = glm::max(0.5f * (maxB - minB), glm::vec3(0.005f));
        outShape.Offset = center;
        outShape.HalfExtent = halfExt;

        if (outShape.ShapeType == CollisionShapeType::Sphere) {
            outShape.Radius = std::max(0.005f, std::max({ halfExt.x, halfExt.y, halfExt.z }));
        } else if (outShape.ShapeType == CollisionShapeType::Capsule) {
            const float axisHalf = (outShape.CapsuleAxis == 0) ? halfExt.x
                                 : ((outShape.CapsuleAxis == 2) ? halfExt.z : halfExt.y);
            const float radA = (outShape.CapsuleAxis == 0) ? halfExt.y : halfExt.x;
            const float radB = (outShape.CapsuleAxis == 2) ? halfExt.y : halfExt.z;
            outShape.Radius = std::max(0.005f, std::max(radA, radB));
            outShape.HalfHeight = std::max(0.005f, axisHalf - outShape.Radius);
        } else if (outShape.ShapeType == CollisionShapeType::Cylinder ||
                   outShape.ShapeType == CollisionShapeType::Cone) {
            outShape.Radius = std::max(0.005f, std::max(halfExt.x, halfExt.z));
            outShape.HalfHeight = std::max(0.005f, halfExt.y);
        }
        return true;
    }

    bool FitColliderToMeshSource(const KiteMeshSource& source, CollisionShape3D& outShape) {
        if (source.Vertices.empty()) {
            return false;
        }
        glm::vec3 minB(1e30f), maxB(-1e30f);
        size_t validCount = 0;
        for (const glm::vec3& v : source.Vertices) {
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) continue;
            minB = glm::min(minB, v);
            maxB = glm::max(maxB, v);
            ++validCount;
        }
        if (validCount == 0) {
            return false;
        }
        return FitColliderToBounds(minB, maxB, outShape);
    }

    bool EntityHasMeshSourceInHierarchy(const Scene& scene, entt::entity entity) {
        const auto& reg = scene.GetRegistry();
        bool found = false;
        auto check = [&](auto& self, entt::entity e, int depth) -> void {
            if (found || depth > 32 || e == entt::null || !reg.valid(e)) return;
            if (reg.all_of<MeshInstance3D>(e)) {
                found = true;
                return;
            }
            if (reg.all_of<HierarchyComponent>(e)) {
                for (entt::entity child : reg.get<HierarchyComponent>(e).Children) {
                    self(self, child, depth + 1);
                }
            }
        };
        check(check, entity, 0);
        return found;
    }

    bool FitColliderToEntityMeshBounds(Scene& scene, entt::entity entity, CollisionShape3D& outShape) {
        auto& reg = scene.GetRegistry();
        if (entity == entt::null || !reg.valid(entity)) {
            return false;
        }

        const bool hasChildren = reg.all_of<HierarchyComponent>(entity) &&
                                 !reg.get<HierarchyComponent>(entity).Children.empty();
        if (!hasChildren && reg.all_of<MeshInstance3D>(entity)) {
            if (auto src = ResolveMeshSourceCPU(reg.get<MeshInstance3D>(entity))) {
                return FitColliderToMeshSource(*src, outShape);
            }
            return false;
        }

        scene.UpdateWorldTransforms();
        glm::mat4 invRoot(1.0f);
        if (reg.all_of<TransformComponent>(entity)) {
            const glm::mat4 rootWorld = scene.GetWorldTransform(entity);
            const float det = glm::determinant(rootWorld);
            if (std::isfinite(det) && std::abs(det) > 1e-8f) {
                invRoot = glm::inverse(rootWorld);
            }
        }

        glm::vec3 minB(1e30f), maxB(-1e30f);
        size_t validCount = 0;
        auto gather = [&](auto& self, entt::entity e, int depth) -> void {
            if (depth > 32 || e == entt::null || !reg.valid(e)) return;
            if (reg.all_of<MeshInstance3D>(e)) {
                if (auto src = ResolveMeshSourceCPU(reg.get<MeshInstance3D>(e))) {
                    const glm::mat4 toLocal = (e == entity)
                        ? glm::mat4(1.0f)
                        : (invRoot * scene.GetWorldTransform(e));
                    for (const glm::vec3& v : src->Vertices) {
                        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) continue;
                        const glm::vec3 localV = (e == entity) ? v : glm::vec3(toLocal * glm::vec4(v, 1.0f));
                        if (!std::isfinite(localV.x) || !std::isfinite(localV.y) || !std::isfinite(localV.z)) continue;
                        minB = glm::min(minB, localV);
                        maxB = glm::max(maxB, localV);
                        ++validCount;
                    }
                }
            }
            if (reg.all_of<HierarchyComponent>(e)) {
                for (entt::entity child : reg.get<HierarchyComponent>(e).Children) {
                    self(self, child, depth + 1);
                }
            }
        };
        gather(gather, entity, 0);
        if (validCount == 0) {
            return false;
        }
        return FitColliderToBounds(minB, maxB, outShape);
    }
}
