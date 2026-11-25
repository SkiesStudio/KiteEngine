#pragma once
#include <glm/glm.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Axle::Geometry {

    // MikkTSpace-compatible tangent and bitangent handedness (w in {-1, +1}) calculation
    // over a vertex array indexed by triangle triplets.
    // VertexT must expose glm::vec3 Position, glm::vec3 Normal, glm::vec4 Tangent, glm::vec2 TexCoord.
    template<typename VertexT>
    inline void ComputeTriangleMeshTangents(VertexT* vertices, size_t vertexCount,
                                            const uint32_t* indices, size_t indexCount) {
        if (!vertices || vertexCount == 0 || !indices || indexCount == 0 || (indexCount % 3) != 0) {
            return;
        }

        std::vector<glm::vec3> tan1(vertexCount, glm::vec3(0.0f));
        std::vector<glm::vec3> tan2(vertexCount, glm::vec3(0.0f));

        for (size_t i = 0; i < indexCount; i += 3) {
            const uint32_t i1 = indices[i];
            const uint32_t i2 = indices[i + 1];
            const uint32_t i3 = indices[i + 2];
            if (i1 >= vertexCount || i2 >= vertexCount || i3 >= vertexCount) {
                continue;
            }

            const glm::vec3& v1 = vertices[i1].Position;
            const glm::vec3& v2 = vertices[i2].Position;
            const glm::vec3& v3 = vertices[i3].Position;

            const glm::vec2& w1 = vertices[i1].TexCoord;
            const glm::vec2& w2 = vertices[i2].TexCoord;
            const glm::vec2& w3 = vertices[i3].TexCoord;

            const float x1 = v2.x - v1.x;
            const float x2 = v3.x - v1.x;
            const float y1 = v2.y - v1.y;
            const float y2 = v3.y - v1.y;
            const float z1 = v2.z - v1.z;
            const float z2 = v3.z - v1.z;

            const float s1 = w2.x - w1.x;
            const float s2 = w3.x - w1.x;
            const float t1 = w2.y - w1.y;
            const float t2 = w3.y - w1.y;

            const float det = (s1 * t2 - s2 * t1);
            if (std::isfinite(det) && std::abs(det) > 1e-7f) {
                const float r = 1.0f / det;
                const glm::vec3 sdir((t2 * x1 - t1 * x2) * r, (t2 * y1 - t1 * y2) * r, (t2 * z1 - t1 * z2) * r);
                const glm::vec3 tdir((s1 * x2 - s2 * x1) * r, (s1 * y2 - s2 * y1) * r, (s1 * z2 - s2 * z1) * r);

                tan1[i1] += sdir;
                tan1[i2] += sdir;
                tan1[i3] += sdir;

                tan2[i1] += tdir;
                tan2[i2] += tdir;
                tan2[i3] += tdir;
            }
        }

        for (size_t a = 0; a < vertexCount; ++a) {
            const float nLenSq = glm::dot(vertices[a].Normal, vertices[a].Normal);
            const glm::vec3 n = (std::isfinite(nLenSq) && nLenSq > 1e-12f)
                ? vertices[a].Normal / std::sqrt(nLenSq)
                : glm::vec3(0.0f, 1.0f, 0.0f);
            const glm::vec3& t = tan1[a];
            const glm::vec3 orthoT = t - n * glm::dot(n, t);
            const float orthoLenSq = glm::dot(orthoT, orthoT);

            if (std::isfinite(orthoLenSq) && orthoLenSq > 1e-7f) {
                const glm::vec3 tangentXYZ = orthoT / std::sqrt(orthoLenSq);
                const float handedness = (glm::dot(glm::cross(n, orthoT), tan2[a]) < 0.0f) ? -1.0f : 1.0f;
                vertices[a].Tangent = glm::vec4(tangentXYZ, handedness);
            } else {
                const glm::vec3 up = (std::abs(n.y) < 0.999f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
                const glm::vec3 tangentXYZ = glm::normalize(glm::cross(up, n));
                vertices[a].Tangent = glm::vec4(tangentXYZ, 1.0f);
            }
        }
    }

    template<typename VertexT>
    inline void ComputeTriangleMeshTangents(std::vector<VertexT>& vertices, const std::vector<uint32_t>& indices) {
        ComputeTriangleMeshTangents(vertices.data(), vertices.size(), indices.data(), indices.size());
    }

    // Re-orthogonalize an authored tangent against a unit normal and preserve/resolve bitangent handedness.
    inline glm::vec4 OrthogonalizeTangent(const glm::vec3& normal, const glm::vec3& tangent, float handedness = 1.0f) {
        const float nLenSq = glm::dot(normal, normal);
        const glm::vec3 n = (std::isfinite(nLenSq) && nLenSq > 1e-12f)
            ? normal / std::sqrt(nLenSq)
            : glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 orthoT = tangent - n * glm::dot(n, tangent);
        const float orthoLenSq = glm::dot(orthoT, orthoT);
        const float sign = (std::isfinite(handedness) && handedness < 0.0f) ? -1.0f : 1.0f;
        if (std::isfinite(orthoLenSq) && orthoLenSq > 1e-10f) {
            return glm::vec4(orthoT / std::sqrt(orthoLenSq), sign);
        }
        const glm::vec3 up = (std::abs(n.y) < 0.999f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
        return glm::vec4(glm::normalize(glm::cross(up, n)), sign);
    }

}
