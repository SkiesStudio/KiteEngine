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

        KITE_API void Reset();

        bool IsValid() const { return !m_Triangles.empty() && m_TotalArea > 1e-7f; }
        float GetTotalArea() const { return m_TotalArea; }
        size_t GetTriangleCount() const { return m_Triangles.size(); }
        const std::string& GetLastError() const { return m_LastError; }

        // Area-weighted barycentric square-root sampling
        KITE_API bool Sample(glm::vec3& outPos, glm::vec3& outNormal, std::mt19937& rng) const;
        KITE_API bool SampleDeterministic(glm::vec3& outPos, glm::vec3& outNormal, float uTri, float uBary1, float uBary2) const;

    private:
        std::vector<ParticleMeshTriangle> m_Triangles;
        std::vector<float> m_Cdf; // Cumulative distribution function normalized [0, 1]
        float m_TotalArea = 0.0f;
        mutable std::string m_LastError;
    };

    using VFXMeshSurfaceSampler = ParticleMeshSampler;

} // namespace Kite
