#pragma once
#include <Kite/Export.hpp>

#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace Kite {

    struct ParticleMeshTriangle {
        glm::vec3 V0{ 0.0f };
        glm::vec3 V1{ 0.0f };
        glm::vec3 V2{ 0.0f };
        glm::vec3 N0{ 0.0f, 1.0f, 0.0f };
        glm::vec3 N1{ 0.0f, 1.0f, 0.0f };
        glm::vec3 N2{ 0.0f, 1.0f, 0.0f };
        float Area = 0.0f;
        bool HasNormals = false;
    };

    struct ParticleMeshVertex {
        glm::vec3 Position{ 0.0f };
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
    };

    struct ParticleMeshAliasEntry {
        float ProbThreshold = 1.0f;
        uint32_t AliasIndex = 0u;
        uint32_t I0 = 0u;
        uint32_t I1 = 0u;
        uint32_t I2 = 0u;
        uint32_t Flags = 0u; // bit0 = HasNormals
    };

    class ParticleMeshSampler {
    public:
        ParticleMeshSampler() = default;
        ~ParticleMeshSampler() = default;

        // Build sampler from vertices, triangle indices, and optional per-vertex normals
        KITE_API bool Build(const std::vector<glm::vec3>& positions,
                   const std::vector<uint32_t>& indices,
                   const std::vector<glm::vec3>& normals = {});

        // Build directly from a list of triangles
        KITE_API bool BuildFromTriangles(const std::vector<ParticleMeshTriangle>& triangles);

        // VFS-resolved mesh loader supporting .kitemesh/.kite/.kitebin, .kiteasset (Mesh/SkeletalMesh), and .skelgeom v3
        KITE_API bool LoadFromVFS(const std::string& vfsPath);

        // In-memory binary codecs for .kitebin (v1/v2) and .skelgeom (v3)
        KITE_API bool LoadFromKiteBinaryBytes(const uint8_t* data, size_t size);
        KITE_API bool LoadFromSkelGeomV3Bytes(const uint8_t* data, size_t size);

        KITE_API static std::shared_ptr<const ParticleMeshSampler> AcquireCached(const std::string& vfsPath);
        KITE_API static void ClearCache();

        KITE_API void Reset();

        bool IsValid() const { return !m_Triangles.empty() && m_TotalArea > 1e-7f && !m_AliasTable.empty(); }
        float GetTotalArea() const { return m_TotalArea; }
        size_t GetTriangleCount() const { return m_Triangles.size(); }
        uint64_t GetContentHash() const { return m_ContentHash; }
        const std::vector<ParticleMeshTriangle>& GetTriangles() const { return m_Triangles; }
        const std::vector<ParticleMeshVertex>& GetVertices() const { return m_Vertices; }
        const std::vector<ParticleMeshAliasEntry>& GetAliasTable() const { return m_AliasTable; }
        const std::string& GetLastError() const { return m_LastError; }

        // Area-weighted barycentric square-root sampling
        KITE_API bool Sample(glm::vec3& outPos, glm::vec3& outNormal, std::mt19937& rng) const;
        KITE_API bool SampleDeterministic(glm::vec3& outPos, glm::vec3& outNormal, float uTri, float uBary1, float uBary2) const;
        KITE_API bool SampleAliasDeterministic(glm::vec3& outPos,
                                               glm::vec3& outNormal,
                                               float uTri,
                                               float uCoin,
                                               float uBary1,
                                               float uBary2) const;

    private:
        void RebuildDistributionAndHash();

        std::vector<ParticleMeshTriangle> m_Triangles;
        std::vector<ParticleMeshVertex> m_Vertices;
        std::vector<ParticleMeshAliasEntry> m_AliasTable;
        std::vector<float> m_Cdf; // Cumulative distribution function normalized [0, 1]
        float m_TotalArea = 0.0f;
        uint64_t m_ContentHash = 0ull;
        mutable std::string m_LastError;
    };

    using VFXMeshSurfaceSampler = ParticleMeshSampler;

} // namespace Kite
