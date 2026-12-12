#include <Kite/BuiltinMeshSource.hpp>
#include <glm/gtc/constants.hpp>
#include <cmath>
namespace Kite {
    std::shared_ptr<const KiteMeshSource> BuildBuiltinMeshSourceCPU(BuiltinMeshId id) {
        auto src = std::make_shared<KiteMeshSource>();
        src->Name = std::string(GetBuiltinMeshDefinition(id)->URI);

        auto appendQuad = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c, const glm::vec3& d) {
            const u32 base = static_cast<u32>(src->Vertices.size());
            src->Vertices.push_back(a);
            src->Vertices.push_back(b);
            src->Vertices.push_back(c);
            src->Vertices.push_back(d);
            src->Indices.push_back(base + 0);
            src->Indices.push_back(base + 1);
            src->Indices.push_back(base + 2);
            src->Indices.push_back(base + 0);
            src->Indices.push_back(base + 2);
            src->Indices.push_back(base + 3);
        };

        if (id == BuiltinMeshId::Cube) {
            const glm::vec3 p[8] = {
                { -0.5f, -0.5f,  0.5f }, {  0.5f, -0.5f,  0.5f }, {  0.5f,  0.5f,  0.5f }, { -0.5f,  0.5f,  0.5f },
                {  0.5f, -0.5f, -0.5f }, { -0.5f, -0.5f, -0.5f }, { -0.5f,  0.5f, -0.5f }, {  0.5f,  0.5f, -0.5f }
            };
            appendQuad(p[0], p[1], p[2], p[3]);
            appendQuad(p[4], p[5], p[6], p[7]);
            appendQuad(p[5], p[0], p[3], p[6]);
            appendQuad(p[1], p[4], p[7], p[2]);
            appendQuad(p[3], p[2], p[7], p[6]);
            appendQuad(p[5], p[4], p[1], p[0]);
            src->HalfExtent = glm::vec3(0.5f);
            src->BoundingSize = glm::vec3(1.0f);
        } else if (id == BuiltinMeshId::Plane) {
            appendQuad({ -0.5f, 0.0f,  0.5f }, {  0.5f, 0.0f,  0.5f }, {  0.5f, 0.0f, -0.5f }, { -0.5f, 0.0f, -0.5f });
            src->HalfExtent = glm::vec3(0.5f, 0.01f, 0.5f);
            src->BoundingSize = glm::vec3(1.0f, 0.02f, 1.0f);
        } else if (id == BuiltinMeshId::Sphere) {
            constexpr int stacks = 8;
            constexpr int slices = 16;
            for (int i = 0; i <= stacks; ++i) {
                const float v = static_cast<float>(i) / stacks;
                const float phi = v * glm::pi<float>();
                for (int j = 0; j <= slices; ++j) {
                    const float u = static_cast<float>(j) / slices;
                    const float theta = u * glm::two_pi<float>();
                    const float x = 0.5f * std::sin(phi) * std::cos(theta);
                    const float y = 0.5f * std::cos(phi);
                    const float z = 0.5f * std::sin(phi) * std::sin(theta);
                    src->Vertices.emplace_back(x, y, z);
                }
            }
            for (int i = 0; i < stacks; ++i) {
                for (int j = 0; j < slices; ++j) {
                    const u32 r1 = static_cast<u32>(i * (slices + 1) + j);
                    const u32 r2 = static_cast<u32>((i + 1) * (slices + 1) + j);
                    src->Indices.push_back(r1);
                    src->Indices.push_back(r2);
                    src->Indices.push_back(r1 + 1);
                    src->Indices.push_back(r1 + 1);
                    src->Indices.push_back(r2);
                    src->Indices.push_back(r2 + 1);
                }
            }
            src->HalfExtent = glm::vec3(0.5f);
            src->BoundingSize = glm::vec3(1.0f);
        } else {
            // Cylinder or Cone approximation on CPU
            constexpr int segs = 16;
            const bool isCone = (id == BuiltinMeshId::Cone);
            const float topR = isCone ? 0.0f : 0.5f;
            const u32 centerTop = static_cast<u32>(src->Vertices.size());
            src->Vertices.emplace_back(0.0f, 0.5f, 0.0f);
            const u32 centerBot = static_cast<u32>(src->Vertices.size());
            src->Vertices.emplace_back(0.0f, -0.5f, 0.0f);
            const u32 ringStart = static_cast<u32>(src->Vertices.size());
            for (int i = 0; i < segs; ++i) {
                const float a = (static_cast<float>(i) / segs) * glm::two_pi<float>();
                const float ca = std::cos(a);
                const float sa = std::sin(a);
                src->Vertices.emplace_back(topR * ca, 0.5f, topR * sa);
                src->Vertices.emplace_back(0.5f * ca, -0.5f, 0.5f * sa);
            }
            for (int i = 0; i < segs; ++i) {
                const u32 next = static_cast<u32>((i + 1) % segs);
                const u32 t0 = ringStart + static_cast<u32>(i) * 2u;
                const u32 b0 = t0 + 1u;
                const u32 t1 = ringStart + next * 2u;
                const u32 b1 = t1 + 1u;
                if (!isCone) {
                    src->Indices.push_back(centerTop);
                    src->Indices.push_back(t1);
                    src->Indices.push_back(t0);
                }
                src->Indices.push_back(centerBot);
                src->Indices.push_back(b0);
                src->Indices.push_back(b1);
                src->Indices.push_back(t0);
                src->Indices.push_back(t1);
                src->Indices.push_back(b0);
                src->Indices.push_back(b0);
                src->Indices.push_back(t1);
                src->Indices.push_back(b1);
            }
            src->HalfExtent = glm::vec3(0.5f);
            src->BoundingSize = glm::vec3(1.0f);
        }
        return src;
    }
}
