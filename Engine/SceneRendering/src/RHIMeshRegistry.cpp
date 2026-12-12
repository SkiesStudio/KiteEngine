#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/SceneMeshResourceResolver.hpp>
#include <Kite/BuiltinMesh.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/StaticMeshlet.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>

#include <filesystem>

namespace Kite {

    using namespace Kite::RHI;

    namespace {
        uint64_t HashMeshAssetKey(const std::string& assetPath) {
            if (assetPath.empty()) return 0ull;
            uint64_t h = 14695981039346656037ull;
            for (unsigned char c : assetPath) {
                h ^= static_cast<uint64_t>(c);
                h *= 1099511628211ull;
            }
            return (h == 0ull) ? 1ull : h;
        }

        bool BuildNanitePayload(const KiteMeshSource& source,
                                const std::string& assetPath,
                                RHIMeshNanitePayload& outPayload) {
            if (source.DerivedClusterDAG.Empty()) {
                return false;
            }
            auto cbvh = std::make_shared<std::vector<uint8_t>>();
            if (!StaticClusterDAGBuilder::PackGPUBVHBlob(source.DerivedClusterDAG, *cbvh, nullptr, true) ||
                cbvh->empty()) {
                return false;
            }
            outPayload.CBVHBlob = std::move(cbvh);
            if (!source.DerivedMeshlets.Empty()) {
                outPayload.Meshlets = std::make_shared<StaticMeshletData>(source.DerivedMeshlets);
            } else {
                outPayload.Meshlets.reset();
            }
            outPayload.AssetKey = HashMeshAssetKey(!assetPath.empty() ? assetPath : source.Name);
            return true;
        }

        std::string CanonicalizeBuiltinNaniteURI(const std::string& assetPath) {
            if (assetPath == "builtin://subdivided_plane" || assetPath == "subdivided_plane") {
                return "builtin://subdivided_plane";
            }
            if (const auto bid = ParseBuiltinMesh(assetPath); bid.has_value()) {
                if (const auto* def = GetBuiltinMeshDefinition(*bid)) {
                    return std::string(def->URI);
                }
            }
            return {};
        }

        bool BuildBuiltinNanitePayload(const std::string& canonicalURI, RHIMeshNanitePayload& outPayload) {
            std::vector<RHIVertex3D> vertices;
            std::vector<uint32_t> indices;
            if (canonicalURI == "builtin://cube") {
                RHIMesh::GenerateCube(1.0f, vertices, indices);
            } else if (canonicalURI == "builtin://sphere") {
                const auto& def = BuiltinMeshes[1];
                RHIMesh::GenerateSphere(def.Radius, def.Stacks, def.Segments, vertices, indices);
            } else if (canonicalURI == "builtin://cylinder") {
                const auto& def = BuiltinMeshes[2];
                RHIMesh::GenerateCylinder(def.Radius, def.Height, def.Segments, vertices, indices);
            } else if (canonicalURI == "builtin://cone") {
                const auto& def = BuiltinMeshes[3];
                RHIMesh::GenerateCone(def.Radius, def.Height, def.Segments, vertices, indices);
            } else if (canonicalURI == "builtin://plane") {
                const auto& def = BuiltinMeshes[4];
                RHIMesh::GeneratePlane(def.Size, def.Size, 1u, 1u, vertices, indices);
            } else if (canonicalURI == "builtin://subdivided_plane") {
                const auto& def = BuiltinMeshes[4];
                RHIMesh::GeneratePlane(def.Size, def.Size, 32u, 32u, vertices, indices);
            } else {
                return false;
            }
            if (vertices.empty() || indices.size() < 3u) {
                return false;
            }

            KiteMeshSource source;
            source.Name = canonicalURI;
            source.Vertices.reserve(vertices.size());
            source.Normals.reserve(vertices.size());
            source.UVs.reserve(vertices.size());
            glm::vec3 minB = vertices[0].Position;
            glm::vec3 maxB = vertices[0].Position;
            for (const auto& v : vertices) {
                source.Vertices.push_back(v.Position);
                source.Normals.push_back(v.Normal);
                source.UVs.push_back(v.TexCoord);
                minB = glm::min(minB, v.Position);
                maxB = glm::max(maxB, v.Position);
            }
            source.Indices.assign(indices.begin(), indices.end());
            source.BoundingSize = maxB - minB;
            source.HalfExtent = source.BoundingSize * 0.5f;

            const auto meshletRes = StaticMeshletBuilder::Build(source, {});
            if (meshletRes.Success && !meshletRes.Data.Empty()) {
                source.DerivedMeshlets = meshletRes.Data;
            }
            const auto dagRes = StaticClusterDAGBuilder::Build(source, {});
            if (!dagRes.Success || dagRes.Data.Empty()) {
                return false;
            }
            source.DerivedClusterDAG = dagRes.Data;
            return BuildNanitePayload(source, canonicalURI, outPayload);
        }
    } // namespace

    RHIMeshRegistry& RHIMeshRegistry::Get() {
        static RHIMeshRegistry s_Instance;
        return s_Instance;
    }

    RHIMeshRegistry::~RHIMeshRegistry() {
        Shutdown();
    }

    bool RHIMeshRegistry::Init() {
        if (m_Initialized && m_Cube && m_Cube->IsValid() && m_Sphere && m_Sphere->IsValid() &&
            m_Cylinder && m_Cylinder->IsValid() && m_Cone && m_Cone->IsValid() && m_Plane && m_Plane->IsValid()) return true;
        auto& device = RHIDevice::Get();
        if (!device.IsNativeReady()) return false;
        Shutdown();

        // Generate built-in primitive meshes with high-fidelity curvature (Godot & Unity parity)
        m_Cube = RHIMesh::CreateCube(1.0f);
        m_Sphere = RHIMesh::CreateSphere(BuiltinMeshes[1].Radius, BuiltinMeshes[1].Stacks, BuiltinMeshes[1].Segments);
        m_Cylinder = RHIMesh::CreateCylinder(BuiltinMeshes[2].Radius, BuiltinMeshes[2].Height, BuiltinMeshes[2].Segments);
        m_Cone = RHIMesh::CreateCone(BuiltinMeshes[3].Radius, BuiltinMeshes[3].Height, BuiltinMeshes[3].Segments);
        m_Plane = RHIMesh::CreatePlane(BuiltinMeshes[4].Size, BuiltinMeshes[4].Size, 1, 1);
        m_SubdividedPlane = RHIMesh::CreatePlane(BuiltinMeshes[4].Size, BuiltinMeshes[4].Size, 32u, 32u);

        if (m_Cube) m_MeshCache["builtin://cube"] = m_Cube;
        if (m_Sphere) m_MeshCache["builtin://sphere"] = m_Sphere;
        if (m_Cylinder) m_MeshCache["builtin://cylinder"] = m_Cylinder;
        if (m_Cone) m_MeshCache["builtin://cone"] = m_Cone;
        if (m_Plane) m_MeshCache["builtin://plane"] = m_Plane;
        if (m_SubdividedPlane) m_MeshCache["builtin://subdivided_plane"] = m_SubdividedPlane;

        if (!m_Cube || !m_Sphere || !m_Cylinder || !m_Cone || !m_Plane) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void RHIMeshRegistry::Shutdown() {
        Clear();
        m_Cube.reset();
        m_Sphere.reset();
        m_Cylinder.reset();
        m_Cone.reset();
        m_Plane.reset();
        m_SubdividedPlane.reset();
        m_Initialized = false;
    }

    std::shared_ptr<RHIMesh> RHIMeshRegistry::GetCube() {
        if ((!m_Cube || !m_Cube->IsValid()) && !Init()) return nullptr;
        return m_Cube;
    }

    std::shared_ptr<RHIMesh> RHIMeshRegistry::GetSphere() {
        if ((!m_Sphere || !m_Sphere->IsValid()) && !Init()) return nullptr;
        return m_Sphere;
    }

    std::shared_ptr<RHIMesh> RHIMeshRegistry::GetCylinder() {
        if ((!m_Cylinder || !m_Cylinder->IsValid()) && !Init()) return nullptr;
        return m_Cylinder;
    }

    std::shared_ptr<RHIMesh> RHIMeshRegistry::GetCone() {
        if ((!m_Cone || !m_Cone->IsValid()) && !Init()) return nullptr;
        return m_Cone;
    }

    std::shared_ptr<RHIMesh> RHIMeshRegistry::GetPlane() {
        if ((!m_Plane || !m_Plane->IsValid()) && !Init()) return nullptr;
        return m_Plane;
    }

    std::shared_ptr<RHIMesh> RHIMeshRegistry::GetSubdividedPlane() {
        if ((!m_SubdividedPlane || !m_SubdividedPlane->IsValid()) && !Init()) return nullptr;
        return m_SubdividedPlane;
    }

    std::shared_ptr<RHIMesh> RHIMeshRegistry::GetMesh(const std::string& key) const {
        auto it = m_MeshCache.find(key);
        if (it != m_MeshCache.end()) return it->second;
        return nullptr;
    }

    const char* RHIMeshRegistry::FindBuiltinURI(const RHIMesh* mesh) const {
        if (!mesh) return nullptr;
        if (mesh == m_Cube.get()) return "builtin://cube";
        if (mesh == m_Sphere.get()) return "builtin://sphere";
        if (mesh == m_Cylinder.get()) return "builtin://cylinder";
        if (mesh == m_Cone.get()) return "builtin://cone";
        if (mesh == m_Plane.get()) return "builtin://plane";
        if (mesh == m_SubdividedPlane.get()) return "builtin://subdivided_plane";
        return nullptr;
    }

    std::shared_ptr<RHIMesh> RHIMeshRegistry::GetProceduralTerrain() {
        auto it = m_MeshCache.find("ProceduralTerrain");
        if (it != m_MeshCache.end() && it->second && it->second->IsValid()) {
            return it->second;
        }

        const uint32_t resX = 16;
        const uint32_t resZ = 16;
        std::vector<float> heights(resX * resZ);
        for (uint32_t z = 0; z < resZ; ++z) {
            for (uint32_t x = 0; x < resX; ++x) {
                heights[z * resX + x] = std::sin(static_cast<float>(x) * 0.4f) * std::cos(static_cast<float>(z) * 0.4f) * 2.0f;
            }
        }
        return GetOrCreateTerrainMesh("ProceduralTerrain", heights, resX, resZ, 2.0f, 1.0f);
    }

    std::shared_ptr<RHIMesh> RHIMeshRegistry::GetOrCreateMesh(const std::string& assetPath) {
        if (assetPath.empty()) return nullptr;
        if (!RHIDevice::Get().IsNativeReady()) return nullptr;

        const bool builtin=ParseBuiltinMesh(assetPath).has_value();
        auto resolved=FileSystem::ResolveAssetPath(assetPath);
        uint64_t revision=FileSystem::GetSourceGeneration();
        if(!builtin) {
            if(!FileSystem::Exists(resolved))return nullptr;
            std::error_code error;
            const auto timestamp=std::filesystem::last_write_time(resolved,error);
            if(!error)revision^=static_cast<uint64_t>(timestamp.time_since_epoch().count());
        }
        auto it = m_MeshCache.find(assetPath);
        if (it != m_MeshCache.end() && it->second && it->second->IsValid() &&
            (builtin || (m_FileRevisions.contains(assetPath)&&m_FileRevisions[assetPath]==revision))) {
            return it->second;
        }

        // Built-in standard primitive aliases
        if (assetPath == "builtin://subdivided_plane") {
            auto subPlane = GetSubdividedPlane();
            if (subPlane) m_MeshCache[assetPath] = subPlane;
            return subPlane;
        }
        if (ParseBuiltinMesh(assetPath) == BuiltinMeshId::Plane) {
            auto plane = GetPlane();
            if (plane) m_MeshCache[assetPath] = plane;
            return plane;
        }
        if (ParseBuiltinMesh(assetPath) == BuiltinMeshId::Cube) {
            auto cube = GetCube();
            if (cube) m_MeshCache[assetPath] = cube;
            return cube;
        }
        if (ParseBuiltinMesh(assetPath) == BuiltinMeshId::Sphere) {
            auto sphere = GetSphere();
            if (sphere) m_MeshCache[assetPath] = sphere;
            return sphere;
        }
        if (ParseBuiltinMesh(assetPath) == BuiltinMeshId::Cylinder) {
            auto cyl = GetCylinder();
            if (cyl) m_MeshCache[assetPath] = cyl;
            return cyl;
        }
        if (ParseBuiltinMesh(assetPath) == BuiltinMeshId::Cone) {
            auto cone = GetCone();
            if (cone) m_MeshCache[assetPath] = cone;
            return cone;
        }

        // Try direct file path
        std::filesystem::path targetPath(assetPath);
        if (!FileSystem::Exists(targetPath)) {
            // Try resolving via FileSystem
            targetPath = Kite::FileSystem::ResolveAssetPath(assetPath);
        }
        if (!FileSystem::Exists(targetPath)) {
            // Try prefixing models/
            targetPath = Kite::FileSystem::ResolveAssetPath("models/" + assetPath);
        }

        if (FileSystem::Exists(targetPath)) {
            auto loaded = Kite::AssetSerializer::LoadMesh(targetPath);
            if (loaded.Success && !loaded.SourceData.Vertices.empty()) {
                const auto& source = loaded.SourceData;
                auto mesh = CreateRHIMeshFromSource(source, targetPath.filename().string());
                if (mesh && mesh->IsValid()) {
                    m_MeshCache[assetPath] = mesh;
                    m_FileRevisions[assetPath] = revision;
                    RHIMeshNanitePayload nanitePayload;
                    if (BuildNanitePayload(source, assetPath, nanitePayload)) {
                        std::lock_guard<std::mutex> lock(m_NaniteMutex);
                        m_NanitePayloads[assetPath] = std::move(nanitePayload);
                    } else {
                        std::lock_guard<std::mutex> lock(m_NaniteMutex);
                        m_NanitePayloads.erase(assetPath);
                    }
                    KITE_CORE_INFO("RHIMeshRegistry: Cached GPU mesh '{0}' ({1} verts, {2} idx, {3} LODs)",
                        assetPath, mesh->GetVertexCount(), mesh->GetIndexCount(), mesh->GetLODCount());
                    return mesh;
                }
            }
        }

        return nullptr;
    }

    std::shared_ptr<RHIMesh> RHIMeshRegistry::GetOrCreateTerrainMesh(const std::string& terrainKey,
                                                                     const std::vector<float>& heightmap,
                                                                     uint32_t width, uint32_t height,
                                                                     float gridSpacing, float heightScale)
    {
        std::string key = terrainKey.empty() ? "Terrain_Default" : terrainKey;
        auto it = m_MeshCache.find(key);
        if (it != m_MeshCache.end() && it->second && it->second->IsValid()) {
            return it->second;
        }

        auto mesh = RHIMesh::CreateTerrainHeightfield(width, height, heightmap, glm::vec3(gridSpacing, heightScale, gridSpacing));
        if (mesh && mesh->IsValid()) {
            m_MeshCache[key] = mesh;
            KITE_CORE_INFO("RHIMeshRegistry: Generated terrain heightfield '{0}' ({1} verts, {2} idx)",
                key, mesh->GetVertexCount(), mesh->GetIndexCount());
            return mesh;
        }

        return nullptr;
    }

    void RHIMeshRegistry::RegisterMesh(const std::string& key, const std::shared_ptr<RHIMesh>& mesh) {
        if (!key.empty() && mesh) {
            m_MeshCache[key] = mesh;
        }
    }

    bool RHIMeshRegistry::ResolveNanitePayload(const std::string& assetPath,
                                                 const KiteMeshSource* optionalSource,
                                                 std::shared_ptr<const StaticMeshletData>& outMeshlets,
                                                 std::shared_ptr<const std::vector<uint8_t>>& outCBVHBlob,
                                                 uint64_t& outAssetKey) {
        const std::string canonicalBuiltin = CanonicalizeBuiltinNaniteURI(assetPath);
        const std::string& cacheKey = !canonicalBuiltin.empty() ? canonicalBuiltin : assetPath;
        if (!cacheKey.empty()) {
            std::lock_guard<std::mutex> lock(m_NaniteMutex);
            auto findIt = m_NanitePayloads.find(cacheKey);
            if (findIt == m_NanitePayloads.end() && !assetPath.empty() && assetPath != cacheKey) {
                findIt = m_NanitePayloads.find(assetPath);
            }
            if (findIt != m_NanitePayloads.end() &&
                findIt->second.CBVHBlob && !findIt->second.CBVHBlob->empty()) {
                outMeshlets = findIt->second.Meshlets;
                outCBVHBlob = findIt->second.CBVHBlob;
                outAssetKey = findIt->second.AssetKey;
                return true;
            }
        }
        if (optionalSource && !optionalSource->DerivedClusterDAG.Empty()) {
            RHIMeshNanitePayload built;
            if (BuildNanitePayload(*optionalSource, cacheKey, built)) {
                outMeshlets = built.Meshlets;
                outCBVHBlob = built.CBVHBlob;
                outAssetKey = built.AssetKey;
                if (!cacheKey.empty()) {
                    std::lock_guard<std::mutex> lock(m_NaniteMutex);
                    m_NanitePayloads[cacheKey] = std::move(built);
                }
                return true;
            }
        }
        if (!canonicalBuiltin.empty()) {
            RHIMeshNanitePayload built;
            if (BuildBuiltinNanitePayload(canonicalBuiltin, built)) {
                outMeshlets = built.Meshlets;
                outCBVHBlob = built.CBVHBlob;
                outAssetKey = built.AssetKey;
                std::lock_guard<std::mutex> lock(m_NaniteMutex);
                m_NanitePayloads[canonicalBuiltin] = std::move(built);
                return true;
            }
        }
        return false;
    }

    void RHIMeshRegistry::Clear() {
        m_MeshCache.clear();
        m_FileRevisions.clear();
        std::lock_guard<std::mutex> lock(m_NaniteMutex);
        m_NanitePayloads.clear();
    }

}
