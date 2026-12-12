#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/RHI/RHIMesh.hpp>

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {
    struct KiteMeshSource;
    struct StaticMeshletData;

    struct RHIMeshNanitePayload {
        std::shared_ptr<const StaticMeshletData> Meshlets;
        std::shared_ptr<const std::vector<uint8_t>> CBVHBlob;
        uint64_t AssetKey = 0ull;
    };

    class RHIMeshRegistry {
    public:
        KITE_API static RHIMeshRegistry& Get();

        RHIMeshRegistry() = default;
        KITE_API ~RHIMeshRegistry();

        RHIMeshRegistry(const RHIMeshRegistry&) = delete;
        RHIMeshRegistry& operator=(const RHIMeshRegistry&) = delete;

        // Initialize built-in primitive shapes
        KITE_API bool Init();

        // Release all registered meshes and free GPU VRAM
        KITE_API void Shutdown();

        // Built-in Primitive Geometry
        KITE_API std::shared_ptr<RHI::RHIMesh> GetCube();
        KITE_API std::shared_ptr<RHI::RHIMesh> GetSphere();
        KITE_API std::shared_ptr<RHI::RHIMesh> GetCylinder();
        KITE_API std::shared_ptr<RHI::RHIMesh> GetCone();
        KITE_API std::shared_ptr<RHI::RHIMesh> GetPlane();
        KITE_API std::shared_ptr<RHI::RHIMesh> GetSubdividedPlane();

        // Retrieve cached mesh by key
        KITE_API std::shared_ptr<RHI::RHIMesh> GetMesh(const std::string& key) const;

        // Returns canonical builtin:// URI if mesh matches a cached built-in primitive, else nullptr.
        KITE_API const char* FindBuiltinURI(const RHI::RHIMesh* mesh) const;

        // Retrieve or generate procedural terrain
        KITE_API std::shared_ptr<RHI::RHIMesh> GetProceduralTerrain();

        // Retrieve or load mesh from file path (.kiteasset / .kitebin)
        KITE_API std::shared_ptr<RHI::RHIMesh> GetOrCreateMesh(const std::string& assetPath);

        // Resolve or build packed Nanite ClusterDAG / Meshlet payloads for a static mesh.
        KITE_API bool ResolveNanitePayload(const std::string& assetPath,
                                           const KiteMeshSource* optionalSource,
                                           std::shared_ptr<const StaticMeshletData>& outMeshlets,
                                           std::shared_ptr<const std::vector<uint8_t>>& outCBVHBlob,
                                           uint64_t& outAssetKey);

        // Retrieve or generate procedural terrain heightfield mesh
        KITE_API std::shared_ptr<RHI::RHIMesh> GetOrCreateTerrainMesh(const std::string& terrainKey,
                                                             const std::vector<float>& heightmap,
                                                             uint32_t width, uint32_t height,
                                                             float gridSpacing = 1.0f,
                                                             float heightScale = 1.0f);

        // Manually register a custom mesh
        KITE_API void RegisterMesh(const std::string& key, const std::shared_ptr<RHI::RHIMesh>& mesh);

        // Clear all cached meshes
        KITE_API void Clear();

        size_t GetMeshCount() const { return m_MeshCache.size(); }

    private:
        std::shared_ptr<RHI::RHIMesh> m_Cube;
        std::shared_ptr<RHI::RHIMesh> m_Sphere;
        std::shared_ptr<RHI::RHIMesh> m_Cylinder;
        std::shared_ptr<RHI::RHIMesh> m_Cone;
        std::shared_ptr<RHI::RHIMesh> m_Plane;
        std::shared_ptr<RHI::RHIMesh> m_SubdividedPlane;

        std::unordered_map<std::string, std::shared_ptr<RHI::RHIMesh>> m_MeshCache;
        std::unordered_map<std::string, uint64_t> m_FileRevisions;
        std::unordered_map<std::string, RHIMeshNanitePayload> m_NanitePayloads;
        std::mutex m_NaniteMutex;
        bool m_Initialized = false;
    };

}
