#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/Log.hpp>
#include <cmath>
#include <algorithm>

namespace Kite::RHI {
    namespace {
        constexpr float PI = 3.14159265358979323846f;
    }

    void RHIMesh::GenerateCube(float size, std::vector<RHIVertex3D>& outVertices, std::vector<uint32_t>& outIndices) {
        float h = size * 0.5f;
        outVertices.clear();
        outVertices.reserve(24);

        // 6 faces * 4 vertices = 24 unique vertices with clean normals and UVs
        struct FaceDef {
            glm::vec3 normal;
            glm::vec4 tangent;
            glm::vec3 corners[4];
        };

        FaceDef faces[6] = {
            // Front (+Z)
            { { 0, 0, 1 }, { 1, 0, 0, 1 }, { { -h, -h,  h }, {  h, -h,  h }, {  h,  h,  h }, { -h,  h,  h } } },
            // Back (-Z)
            { { 0, 0,-1 }, {-1, 0, 0, 1 }, { {  h, -h, -h }, { -h, -h, -h }, { -h,  h, -h }, {  h,  h, -h } } },
            // Top (+Y)
            { { 0, 1, 0 }, { 1, 0, 0, 1 }, { { -h,  h,  h }, {  h,  h,  h }, {  h,  h, -h }, { -h,  h, -h } } },
            // Bottom (-Y)
            { { 0,-1, 0 }, { 1, 0, 0, 1 }, { { -h, -h, -h }, {  h, -h, -h }, {  h, -h,  h }, { -h, -h,  h } } },
            // Right (+X)
            { { 1, 0, 0 }, { 0, 0,-1, 1 }, { {  h, -h,  h }, {  h, -h, -h }, {  h,  h, -h }, {  h,  h,  h } } },
            // Left (-X)
            { {-1, 0, 0 }, { 0, 0, 1, 1 }, { { -h, -h, -h }, { -h, -h,  h }, { -h,  h,  h }, { -h,  h, -h } } }
        };

        glm::vec2 uvs[4] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };

        outIndices.clear();
        outIndices.reserve(36);

        for (int f = 0; f < 6; ++f) {
            uint32_t baseIdx = static_cast<uint32_t>(outVertices.size());
            for (int v = 0; v < 4; ++v) {
                RHIVertex3D vert;
                vert.Position = faces[f].corners[v];
                vert.Normal = faces[f].normal;
                vert.Tangent = faces[f].tangent;
                vert.TexCoord = uvs[v];
                vert.Color = glm::vec4(1.0f);
                outVertices.push_back(vert);
            }

            outIndices.push_back(baseIdx + 0);
            outIndices.push_back(baseIdx + 1);
            outIndices.push_back(baseIdx + 2);
            outIndices.push_back(baseIdx + 2);
            outIndices.push_back(baseIdx + 3);
            outIndices.push_back(baseIdx + 0);
        }
    }

    void RHIMesh::GenerateSphere(float radius, uint32_t stacks, uint32_t sectors,
                                 std::vector<RHIVertex3D>& outVertices, std::vector<uint32_t>& outIndices) {
        outVertices.clear();
        outIndices.clear();

        for (uint32_t i = 0; i <= stacks; ++i) {
            float v = static_cast<float>(i) / static_cast<float>(stacks);
            float phi = v * PI;
            float sinPhi = std::sin(phi);
            float cosPhi = std::cos(phi);
            if (i == 0u) {
                sinPhi = 0.0f;
                cosPhi = 1.0f;
            } else if (i == stacks) {
                sinPhi = 0.0f;
                cosPhi = -1.0f;
            }

            for (uint32_t j = 0; j <= sectors; ++j) {
                float u = static_cast<float>(j) / static_cast<float>(sectors);
                float theta = u * 2.0f * PI;
                float cosTheta = std::cos(theta);
                float sinTheta = std::sin(theta);
                if (j == 0u || j == sectors) {
                    cosTheta = 1.0f;
                    sinTheta = 0.0f;
                }

                float x = cosTheta * sinPhi;
                float y = cosPhi;
                float z = sinTheta * sinPhi;

                glm::vec3 norm(x, y, z);
                glm::vec3 pos = norm * radius;

                RHIVertex3D vert;
                vert.Position = pos;
                vert.Normal = norm;
                vert.TexCoord = glm::vec2(u, v);
                vert.Color = glm::vec4(1.0f);

                // Tangent along longitude
                glm::vec3 tangent(-sinTheta, 0.0f, cosTheta);
                if (glm::dot(tangent, tangent) > 1e-6f) {
                    vert.Tangent = glm::vec4(glm::normalize(tangent), 1.0f);
                } else {
                    vert.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                }

                outVertices.push_back(vert);
            }
        }

        for (uint32_t i = 0; i < stacks; ++i) {
            uint32_t k1 = i * (sectors + 1);
            uint32_t k2 = k1 + sectors + 1;

            for (uint32_t j = 0; j < sectors; ++j, ++k1, ++k2) {
                if (i != 0) {
                    outIndices.push_back(k1);
                    outIndices.push_back(k1 + 1);
                    outIndices.push_back(k2);
                }
                if (i != (stacks - 1)) {
                    outIndices.push_back(k1 + 1);
                    outIndices.push_back(k2 + 1);
                    outIndices.push_back(k2);
                }
            }
        }
    }

    void RHIMesh::GenerateCylinder(float radius, float height, uint32_t segments,
                                   std::vector<RHIVertex3D>& outVertices, std::vector<uint32_t>& outIndices) {
        outVertices.clear();
        outIndices.clear();
        float halfH = height * 0.5f;

        // Sides
        uint32_t baseSideIdx = static_cast<uint32_t>(outVertices.size());
        for (uint32_t i = 0; i <= segments; ++i) {
            float u = static_cast<float>(i) / static_cast<float>(segments);
            float theta = u * 2.0f * PI;
            float cosT = std::cos(theta);
            float sinT = std::sin(theta);

            glm::vec3 normal(cosT, 0.0f, sinT);
            glm::vec4 tangent(-sinT, 0.0f, cosT, 1.0f);

            // Top vertex
            RHIVertex3D vTop;
            vTop.Position = glm::vec3(cosT * radius, halfH, sinT * radius);
            vTop.Normal = normal;
            vTop.Tangent = tangent;
            vTop.TexCoord = glm::vec2(u, 1.0f);
            vTop.Color = glm::vec4(1.0f);
            outVertices.push_back(vTop);

            // Bottom vertex
            RHIVertex3D vBot;
            vBot.Position = glm::vec3(cosT * radius, -halfH, sinT * radius);
            vBot.Normal = normal;
            vBot.Tangent = tangent;
            vBot.TexCoord = glm::vec2(u, 0.0f);
            vBot.Color = glm::vec4(1.0f);
            outVertices.push_back(vBot);
        }

        for (uint32_t i = 0; i < segments; ++i) {
            uint32_t idx = baseSideIdx + i * 2;
            outIndices.push_back(idx);
            outIndices.push_back(idx + 1);
            outIndices.push_back(idx + 2);

            outIndices.push_back(idx + 2);
            outIndices.push_back(idx + 1);
            outIndices.push_back(idx + 3);
        }
    }

    void RHIMesh::GenerateCone(float radius, float height, uint32_t segments,
                               std::vector<RHIVertex3D>& outVertices, std::vector<uint32_t>& outIndices) {
        outVertices.clear();
        outIndices.clear();

        float slant = std::sqrt(radius * radius + height * height);
        float cosAlpha = radius / slant;
        float sinAlpha = height / slant;

        for (uint32_t i = 0; i <= segments; ++i) {
            float u = static_cast<float>(i) / static_cast<float>(segments);
            float theta = u * 2.0f * PI;
            float cosT = std::cos(theta);
            float sinT = std::sin(theta);

            glm::vec3 normal(cosT * sinAlpha, cosAlpha, sinT * sinAlpha);
            glm::vec4 tangent(-sinT, 0.0f, cosT, 1.0f);

            // Apex
            RHIVertex3D vApex;
            vApex.Position = glm::vec3(0.0f, height * 0.5f, 0.0f);
            vApex.Normal = normal;
            vApex.Tangent = tangent;
            vApex.TexCoord = glm::vec2(u, 1.0f);
            vApex.Color = glm::vec4(1.0f);
            outVertices.push_back(vApex);

            // Base
            RHIVertex3D vBase;
            vBase.Position = glm::vec3(cosT * radius, -height * 0.5f, sinT * radius);
            vBase.Normal = normal;
            vBase.Tangent = tangent;
            vBase.TexCoord = glm::vec2(u, 0.0f);
            vBase.Color = glm::vec4(1.0f);
            outVertices.push_back(vBase);
        }

        for (uint32_t i = 0; i < segments; ++i) {
            uint32_t idx = i * 2;
            outIndices.push_back(idx);
            outIndices.push_back(idx + 1);
            outIndices.push_back(idx + 3);
        }
    }

    void RHIMesh::GeneratePlane(float sizeX, float sizeZ, uint32_t resX, uint32_t resZ,
                                std::vector<RHIVertex3D>& outVertices, std::vector<uint32_t>& outIndices) {
        outVertices.clear();
        outIndices.clear();

        float halfX = sizeX * 0.5f;
        float halfZ = sizeZ * 0.5f;

        for (uint32_t z = 0; z <= resZ; ++z) {
            float fz = static_cast<float>(z) / static_cast<float>(resZ);
            float posZ = -halfZ + fz * sizeZ;

            for (uint32_t x = 0; x <= resX; ++x) {
                float fx = static_cast<float>(x) / static_cast<float>(resX);
                float posX = -halfX + fx * sizeX;

                RHIVertex3D vert;
                vert.Position = glm::vec3(posX, 0.0f, posZ);
                vert.Normal = glm::vec3(0.0f, 1.0f, 0.0f);
                vert.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                vert.TexCoord = glm::vec2(fx, fz);
                vert.Color = glm::vec4(1.0f);
                outVertices.push_back(vert);
            }
        }

        for (uint32_t z = 0; z < resZ; ++z) {
            for (uint32_t x = 0; x < resX; ++x) {
                uint32_t i0 = z * (resX + 1) + x;
                uint32_t i1 = i0 + 1;
                uint32_t i2 = (z + 1) * (resX + 1) + x;
                uint32_t i3 = i2 + 1;

                outIndices.push_back(i0);
                outIndices.push_back(i2);
                outIndices.push_back(i1);

                outIndices.push_back(i1);
                outIndices.push_back(i2);
                outIndices.push_back(i3);
            }
        }
    }

    void RHIMesh::GenerateTerrainHeightfield(uint32_t resX, uint32_t resZ, const std::vector<float>& heights,
                                            const glm::vec3& scale, const glm::vec3& origin,
                                            const std::vector<glm::vec4>& splatWeights,
                                            std::vector<RHIVertex3D>& outVertices, std::vector<uint32_t>& outIndices) {
        outVertices.clear();
        outIndices.clear();

        if (resX < 2 || resZ < 2 || heights.size() < resX * resZ) {
            return;
        }

        outVertices.reserve(resX * resZ);
        outIndices.reserve((resX - 1) * (resZ - 1) * 6);

        auto GetHeight = [&](int x, int z) -> float {
            x = std::clamp(x, 0, static_cast<int>(resX) - 1);
            z = std::clamp(z, 0, static_cast<int>(resZ) - 1);
            return heights[z * resX + x];
        };

        for (uint32_t z = 0; z < resZ; ++z) {
            for (uint32_t x = 0; x < resX; ++x) {
                float h = heights[z * resX + x];
                glm::vec3 pos = origin + glm::vec3(static_cast<float>(x) * scale.x, h * scale.y, static_cast<float>(z) * scale.z);

                // Central difference normal
                float hL = GetHeight(static_cast<int>(x) - 1, static_cast<int>(z));
                float hR = GetHeight(static_cast<int>(x) + 1, static_cast<int>(z));
                float hD = GetHeight(static_cast<int>(x), static_cast<int>(z) - 1);
                float hU = GetHeight(static_cast<int>(x), static_cast<int>(z) + 1);

                glm::vec3 normal(
                    (hL - hR) * scale.y,
                    2.0f * scale.x,
                    (hD - hU) * scale.y
                );
                normal = glm::normalize(normal);

                glm::vec4 tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                glm::vec2 uv(static_cast<float>(x) / static_cast<float>(resX - 1),
                             static_cast<float>(z) / static_cast<float>(resZ - 1));

                glm::vec4 splat = (!splatWeights.empty() && (z * resX + x) < splatWeights.size())
                    ? splatWeights[z * resX + x]
                    : glm::vec4(1.0f, 0.0f, 0.0f, 0.0f); // Default to layer 0 (Grass)

                RHIVertex3D vert;
                vert.Position = pos;
                vert.Normal = normal;
                vert.Tangent = tangent;
                vert.TexCoord = uv;
                vert.Color = splat;
                outVertices.push_back(vert);
            }
        }

        for (uint32_t z = 0; z < resZ - 1; ++z) {
            for (uint32_t x = 0; x < resX - 1; ++x) {
                uint32_t i0 = z * resX + x;
                uint32_t i1 = i0 + 1;
                uint32_t i2 = (z + 1) * resX + x;
                uint32_t i3 = i2 + 1;

                outIndices.push_back(i0);
                outIndices.push_back(i2);
                outIndices.push_back(i1);

                outIndices.push_back(i1);
                outIndices.push_back(i2);
                outIndices.push_back(i3);
            }
        }
    }

    // --- Synchronous Factory Constructors ---

    std::shared_ptr<RHIMesh> RHIMesh::CreateCube(float size) {
        std::vector<RHIVertex3D> vertices;
        std::vector<uint32_t> indices;
        GenerateCube(size, vertices, indices);

        auto mesh = std::make_shared<RHIMesh>();
        mesh->Init(vertices, indices, "Cube");
        return mesh;
    }

    std::shared_ptr<RHIMesh> RHIMesh::CreateSphere(float radius, uint32_t stacks, uint32_t sectors) {
        std::vector<RHIVertex3D> vertices;
        std::vector<uint32_t> indices;
        GenerateSphere(radius, stacks, sectors, vertices, indices);

        auto mesh = std::make_shared<RHIMesh>();
        mesh->Init(vertices, indices, "Sphere");
        return mesh;
    }

    std::shared_ptr<RHIMesh> RHIMesh::CreateCylinder(float radius, float height, uint32_t segments) {
        std::vector<RHIVertex3D> vertices;
        std::vector<uint32_t> indices;
        GenerateCylinder(radius, height, segments, vertices, indices);

        auto mesh = std::make_shared<RHIMesh>();
        mesh->Init(vertices, indices, "Cylinder");
        return mesh;
    }

    std::shared_ptr<RHIMesh> RHIMesh::CreateCone(float radius, float height, uint32_t segments) {
        std::vector<RHIVertex3D> vertices;
        std::vector<uint32_t> indices;
        GenerateCone(radius, height, segments, vertices, indices);

        auto mesh = std::make_shared<RHIMesh>();
        mesh->Init(vertices, indices, "Cone");
        return mesh;
    }

    std::shared_ptr<RHIMesh> RHIMesh::CreatePlane(float sizeX, float sizeZ, uint32_t resX, uint32_t resZ) {
        std::vector<RHIVertex3D> vertices;
        std::vector<uint32_t> indices;
        GeneratePlane(sizeX, sizeZ, resX, resZ, vertices, indices);

        auto mesh = std::make_shared<RHIMesh>();
        mesh->Init(vertices, indices, "Plane");
        return mesh;
    }

    static void GenerateKiteMeshGeometry(const std::vector<glm::vec3>& positions,
                                         const std::vector<uint32_t>& indices,
                                         const glm::vec4& color,
                                         float creaseAngleDegrees,
                                         std::vector<RHIVertex3D>& outVertices,
                                         std::vector<uint32_t>& outIndices);

    namespace {
        bool BuildRawRHIVertices(const std::vector<glm::vec3>& positions,
                                 const std::vector<uint32_t>& indices,
                                 const std::vector<glm::vec3>& normals,
                                 const std::vector<glm::vec2>& uvs,
                                 const glm::vec4& color,
                                 std::vector<RHIVertex3D>& outVertices) {
            if (positions.empty() || indices.empty()) return false;
            outVertices.resize(positions.size());
            for (size_t i = 0; i < positions.size(); ++i) {
                outVertices[i].Position = positions[i];
                outVertices[i].Normal = (i < normals.size()) ? normals[i] : glm::vec3(0.0f, 1.0f, 0.0f);
                outVertices[i].TexCoord = (i < uvs.size()) ? uvs[i] : glm::vec2(0.0f);
                outVertices[i].Color = color;
                outVertices[i].Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
            }
            if (normals.size() != positions.size()) {
                for (auto& vertex : outVertices) vertex.Normal = glm::vec3(0);
                for (size_t i = 0; i + 2 < indices.size(); i += 3) {
                    const auto a = indices[i], b = indices[i + 1], c = indices[i + 2];
                    if (a >= outVertices.size() || b >= outVertices.size() || c >= outVertices.size()) return false;
                    const auto n = glm::cross(positions[b] - positions[a], positions[c] - positions[a]);
                    outVertices[a].Normal += n;
                    outVertices[b].Normal += n;
                    outVertices[c].Normal += n;
                }
                for (auto& vertex : outVertices) {
                    vertex.Normal = glm::length(vertex.Normal) > 1e-6f ? glm::normalize(vertex.Normal) : glm::vec3(0, 1, 0);
                }
            }
            ComputeMeshTangents(outVertices, indices);
            return true;
        }
    } // namespace

    std::shared_ptr<RHIMesh> RHIMesh::CreateFromRaw(const std::vector<glm::vec3>& positions, const std::vector<uint32_t>& indices,
                                                    const std::vector<glm::vec3>& normals, const std::vector<glm::vec2>& uvs,
                                                    const glm::vec4& color, const std::string& name) {
        std::vector<RHIVertex3D> vertices;
        if (!BuildRawRHIVertices(positions, indices, normals, uvs, color, vertices)) return nullptr;

        auto mesh = std::make_shared<RHIMesh>();
        mesh->Init(vertices, indices, name.empty() ? "RawMesh" : name);
        return mesh;
    }

    std::shared_ptr<RHIMesh> RHIMesh::CreateFromRawWithLODs(const std::vector<RHIRawMeshLODInput>& levels,
                                                            const glm::vec4& color, const std::string& name,
                                                            float creaseAngleDegrees) {
        if (levels.empty() || levels[0].Positions.empty() || levels[0].Indices.empty()) {
            return nullptr;
        }
        std::vector<RHIMeshLODLevelInput> converted;
        converted.reserve(levels.size());
        for (const auto& src : levels) {
            if (src.Positions.empty() || src.Indices.empty()) break;
            RHIMeshLODLevelInput level{};
            level.RelativeError = src.RelativeError;
            level.ObjectSpaceError = src.ObjectSpaceError;
            if (src.UVs.size() == src.Positions.size()) {
                if (!BuildRawRHIVertices(src.Positions, src.Indices, src.Normals, src.UVs, color, level.Vertices)) {
                    break;
                }
                level.Indices = src.Indices;
            } else {
                GenerateKiteMeshGeometry(src.Positions, src.Indices, color, creaseAngleDegrees, level.Vertices, level.Indices);
                if (level.Vertices.empty() || level.Indices.empty()) break;
            }
            converted.push_back(std::move(level));
        }
        if (converted.empty()) return nullptr;
        if (converted.size() == 1u) {
            auto mesh = std::make_shared<RHIMesh>();
            mesh->Init(converted[0].Vertices, converted[0].Indices, name.empty() ? "RawMeshLOD0" : name);
            return mesh;
        }
        auto mesh = std::make_shared<RHIMesh>();
        if (!mesh->InitWithLODs(converted, name.empty() ? "RawMeshLODs" : name)) {
            return nullptr;
        }
        return mesh;
    }

    static void GenerateKiteMeshGeometry(const std::vector<glm::vec3>& positions,
                                         const std::vector<uint32_t>& indices,
                                         const glm::vec4& color,
                                         float creaseAngleDegrees,
                                         std::vector<RHIVertex3D>& outVertices,
                                         std::vector<uint32_t>& outIndices) {
        outVertices.clear();
        outIndices.clear();
        if (positions.empty() || indices.empty()) return;

        glm::vec3 minB(1e9f);
        glm::vec3 maxB(-1e9f);
        for (const auto& p : positions) {
            minB = glm::min(minB, p);
            maxB = glm::max(maxB, p);
        }
        glm::vec3 size = glm::max(maxB - minB, glm::vec3(0.01f));

        // If creaseAngleDegrees <= 0.0f, perform standard smooth normal accumulation without splitting vertices
        if (creaseAngleDegrees <= 0.0f) {
            outVertices.resize(positions.size());
            outIndices = indices;

            for (size_t i = 0; i < positions.size(); ++i) {
                outVertices[i].Position = positions[i];
                outVertices[i].Normal = glm::vec3(0.0f);
                outVertices[i].TexCoord = glm::vec2((positions[i].x - minB.x) / size.x, (positions[i].z - minB.z) / size.z);
                outVertices[i].Color = color;
                outVertices[i].Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
            }

            for (size_t i = 0; i < indices.size(); i += 3) {
                uint32_t i0 = indices[i];
                uint32_t i1 = indices[i + 1];
                uint32_t i2 = indices[i + 2];
                if (i0 < positions.size() && i1 < positions.size() && i2 < positions.size()) {
                    glm::vec3 e1 = positions[i1] - positions[i0];
                    glm::vec3 e2 = positions[i2] - positions[i0];
                    glm::vec3 fn = glm::cross(e1, e2);
                    outVertices[i0].Normal += fn;
                    outVertices[i1].Normal += fn;
                    outVertices[i2].Normal += fn;
                }
            }

            for (auto& v : outVertices) {
                float len = glm::length(v.Normal);
                v.Normal = (len > 1e-6f) ? (v.Normal / len) : glm::vec3(0.0f, 1.0f, 0.0f);
            }

            ComputeMeshTangents(outVertices, outIndices);
            return;
        }

        const size_t numTriangles = indices.size() / 3;
        std::vector<glm::vec3> faceNormals(numTriangles);
        for (size_t t = 0; t < numTriangles; ++t) {
            uint32_t i0 = indices[t * 3];
            uint32_t i1 = indices[t * 3 + 1];
            uint32_t i2 = indices[t * 3 + 2];
            if (i0 < positions.size() && i1 < positions.size() && i2 < positions.size()) {
                glm::vec3 e1 = positions[i1] - positions[i0];
                glm::vec3 e2 = positions[i2] - positions[i0];
                glm::vec3 cr = glm::cross(e1, e2);
                float len = glm::length(cr);
                faceNormals[t] = (len > 1e-6f) ? (cr / len) : glm::vec3(0.0f, 1.0f, 0.0f);
            } else {
                faceNormals[t] = glm::vec3(0.0f, 1.0f, 0.0f);
            }
        }

        // Map each position index to its incident triangle corners: (triangleIndex, cornerIndex)
        std::vector<std::vector<std::pair<uint32_t, uint32_t>>> vertexIncidentCorners(positions.size());
        for (uint32_t t = 0; t < static_cast<uint32_t>(numTriangles); ++t) {
            for (uint32_t c = 0; c < 3; ++c) {
                uint32_t vi = indices[t * 3 + c];
                if (vi < positions.size()) {
                    vertexIncidentCorners[vi].push_back({ t, c });
                }
            }
        }

        outIndices.resize(indices.size());
        const float cosCrease = std::cos(glm::radians(creaseAngleDegrees));

        // For each original position, group incident corners by crease angle
        for (size_t vi = 0; vi < positions.size(); ++vi) {
            const auto& corners = vertexIncidentCorners[vi];
            if (corners.empty()) continue;

            struct SmoothingGroup {
                glm::vec3 AccumulatedNormal{ 0.0f };
                glm::vec3 RepNormal{ 0.0f };
                std::vector<std::pair<uint32_t, uint32_t>> GroupCorners;
            };

            std::vector<SmoothingGroup> groups;

            for (const auto& corner : corners) {
                uint32_t t = corner.first;
                const glm::vec3& fn = faceNormals[t];

                bool matched = false;
                for (auto& g : groups) {
                    if (glm::dot(fn, g.RepNormal) >= cosCrease) {
                        g.AccumulatedNormal += fn;
                        g.GroupCorners.push_back(corner);
                        matched = true;
                        break;
                    }
                }

                if (!matched) {
                    SmoothingGroup newG;
                    newG.AccumulatedNormal = fn;
                    newG.RepNormal = fn;
                    newG.GroupCorners.push_back(corner);
                    groups.push_back(newG);
                }
            }

            // Create an output vertex for each smoothing group
            for (auto& g : groups) {
                glm::vec3 norm = (glm::dot(g.AccumulatedNormal, g.AccumulatedNormal) > 1e-6f)
                    ? glm::normalize(g.AccumulatedNormal)
                    : g.RepNormal;

                RHIVertex3D vert;
                vert.Position = positions[vi];
                vert.Normal = norm;
                vert.TexCoord = glm::vec2((positions[vi].x - minB.x) / size.x, (positions[vi].z - minB.z) / size.z);
                vert.Color = color;
                vert.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);

                uint32_t newVertexIndex = static_cast<uint32_t>(outVertices.size());
                outVertices.push_back(vert);

                for (const auto& corner : g.GroupCorners) {
                    outIndices[corner.first * 3 + corner.second] = newVertexIndex;
                }
            }
        }

        ComputeMeshTangents(outVertices, outIndices);
    }

    std::shared_ptr<RHIMesh> RHIMesh::CreateFromKiteMesh(const std::vector<glm::vec3>& positions, const std::vector<uint32_t>& indices,
                                                         const glm::vec4& color, const std::string& name,
                                                         float creaseAngleDegrees) {
        if (positions.empty() || indices.empty()) return nullptr;

        std::vector<RHIVertex3D> vertices;
        std::vector<uint32_t> outIndices;
        GenerateKiteMeshGeometry(positions, indices, color, creaseAngleDegrees, vertices, outIndices);

        auto mesh = std::make_shared<RHIMesh>();
        mesh->Init(vertices, outIndices, name.empty() ? "KiteMesh" : name);
        return mesh;
    }

    std::shared_ptr<RHIMesh> RHIMesh::CreateTerrainHeightfield(uint32_t resX, uint32_t resZ, const std::vector<float>& heights,
                                                               const glm::vec3& scale, const glm::vec3& origin,
                                                               const std::vector<glm::vec4>& splatWeights) {
        std::vector<RHIVertex3D> vertices;
        std::vector<uint32_t> indices;
        GenerateTerrainHeightfield(resX, resZ, heights, scale, origin, splatWeights, vertices, indices);

        auto mesh = std::make_shared<RHIMesh>();
        mesh->Init(vertices, indices, "TerrainHeightfield");
        return mesh;
    }

    // --- Streamed Factory Constructors ---

    std::shared_ptr<RHIMesh> RHIMesh::StreamCube(RHIStreamer& streamer, RHICommandBuffer& cmd, float size) {
        std::vector<RHIVertex3D> vertices;
        std::vector<uint32_t> indices;
        GenerateCube(size, vertices, indices);

        auto mesh = std::make_shared<RHIMesh>();
        if (!mesh->StreamUpload(streamer, cmd, vertices, indices, "StreamedCube")) return nullptr;
        return mesh;
    }

    std::shared_ptr<RHIMesh> RHIMesh::StreamSphere(RHIStreamer& streamer, RHICommandBuffer& cmd, float radius, uint32_t stacks, uint32_t sectors) {
        std::vector<RHIVertex3D> vertices;
        std::vector<uint32_t> indices;
        GenerateSphere(radius, stacks, sectors, vertices, indices);

        auto mesh = std::make_shared<RHIMesh>();
        if (!mesh->StreamUpload(streamer, cmd, vertices, indices, "StreamedSphere")) return nullptr;
        return mesh;
    }

    std::shared_ptr<RHIMesh> RHIMesh::StreamPlane(RHIStreamer& streamer, RHICommandBuffer& cmd, float sizeX, float sizeZ, uint32_t resX, uint32_t resZ) {
        std::vector<RHIVertex3D> vertices;
        std::vector<uint32_t> indices;
        GeneratePlane(sizeX, sizeZ, resX, resZ, vertices, indices);

        auto mesh = std::make_shared<RHIMesh>();
        if (!mesh->StreamUpload(streamer, cmd, vertices, indices, "StreamedPlane")) return nullptr;
        return mesh;
    }

    std::shared_ptr<RHIMesh> RHIMesh::StreamFromKiteMesh(RHIStreamer& streamer, RHICommandBuffer& cmd,
                                                         const std::vector<glm::vec3>& positions, const std::vector<uint32_t>& indices,
                                                         const glm::vec4& color, const std::string& name,
                                                         float creaseAngleDegrees) {
        if (positions.empty() || indices.empty()) return nullptr;

        std::vector<RHIVertex3D> vertices;
        std::vector<uint32_t> outIndices;
        GenerateKiteMeshGeometry(positions, indices, color, creaseAngleDegrees, vertices, outIndices);

        auto mesh = std::make_shared<RHIMesh>();
        if (!mesh->StreamUpload(streamer, cmd, vertices, outIndices, name)) return nullptr;
        return mesh;
    }

    std::shared_ptr<RHIMesh> RHIMesh::StreamTerrainHeightfield(RHIStreamer& streamer, RHICommandBuffer& cmd,
                                                               uint32_t resX, uint32_t resZ, const std::vector<float>& heights,
                                                               const glm::vec3& scale, const glm::vec3& origin,
                                                               const std::vector<glm::vec4>& splatWeights) {
        std::vector<RHIVertex3D> vertices;
        std::vector<uint32_t> indices;
        GenerateTerrainHeightfield(resX, resZ, heights, scale, origin, splatWeights, vertices, indices);

        auto mesh = std::make_shared<RHIMesh>();
        if (!mesh->StreamUpload(streamer, cmd, vertices, indices, "StreamedTerrain")) return nullptr;
        return mesh;
    }

}
