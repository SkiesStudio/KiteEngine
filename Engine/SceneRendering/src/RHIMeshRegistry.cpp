#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/SceneMeshResourceResolver.hpp>
#include <Kite/BuiltinMesh.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/AssetSerializer.hpp>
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
        if (!assetPath.empty()) {
            std::lock_guard<std::mutex> lock(m_NaniteMutex);
            if (const auto it = m_NanitePayloads.find(assetPath); it != m_NanitePayloads.end() &&
                it->second.CBVHBlob && !it->second.CBVHBlob->empty()) {
                outMeshlets = it->second.Meshlets;
                outCBVHBlob = it->second.CBVHBlob;
                outAssetKey = it->second.AssetKey;
                return true;
            }
        }
        if (optionalSource && !optionalSource->DerivedClusterDAG.Empty()) {
            RHIMeshNanitePayload built;
            if (BuildNanitePayload(*optionalSource, assetPath, built)) {
                outMeshlets = built.Meshlets;
                outCBVHBlob = built.CBVHBlob;
                outAssetKey = built.AssetKey;
                if (!assetPath.empty()) {
                    std::lock_guard<std::mutex> lock(m_NaniteMutex);
                    m_NanitePayloads[assetPath] = std::move(built);
                }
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
