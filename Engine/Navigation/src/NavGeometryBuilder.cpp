#include <Kite/Navigation/NavGeometryBuilder.hpp>
#include <Kite/CryptoHash.hpp>

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <tuple>

namespace Kite::Navigation {

    namespace {

        struct QuantizedVec3 {
            int64_t X = 0;
            int64_t Y = 0;
            int64_t Z = 0;

            bool operator==(const QuantizedVec3& o) const noexcept = default;

            bool operator<(const QuantizedVec3& o) const noexcept {
                return std::tie(X, Y, Z) < std::tie(o.X, o.Y, o.Z);
            }
        };

        struct CanonicalTri {
            QuantizedVec3 Q0;
            QuantizedVec3 Q1;
            QuantizedVec3 Q2;
            uint8_t AreaId = static_cast<uint8_t>(NavAreaId::Walkable);
            uint8_t SourceKind = 0;

            bool operator<(const CanonicalTri& o) const noexcept {
                return std::tie(Q0, Q1, Q2, AreaId, SourceKind) <
                       std::tie(o.Q0, o.Q1, o.Q2, o.AreaId, o.SourceKind);
            }

            bool operator==(const CanonicalTri& o) const noexcept = default;
        };

        [[nodiscard]] QuantizedVec3 Quantize1mm(const glm::vec3& v) noexcept {
            return QuantizedVec3{
                static_cast<int64_t>(std::llround(static_cast<double>(v.x) * 1000.0)),
                static_cast<int64_t>(std::llround(static_cast<double>(v.y) * 1000.0)),
                static_cast<int64_t>(std::llround(static_cast<double>(v.z) * 1000.0))
            };
        }

        [[nodiscard]] glm::vec3 Dequantize1mm(const QuantizedVec3& q) noexcept {
            return glm::vec3{
                static_cast<float>(static_cast<double>(q.X) * 0.001),
                static_cast<float>(static_cast<double>(q.Y) * 0.001),
                static_cast<float>(static_cast<double>(q.Z) * 0.001)
            };
        }

        [[nodiscard]] int64_t QuantizeFloat1mm(float v) noexcept {
            return static_cast<int64_t>(std::llround(static_cast<double>(v) * 1000.0));
        }

        [[nodiscard]] uint32_t FloatBits(float v) noexcept {
            if (v == 0.0f) {
                v = 0.0f; // Canonicalize -0.0f -> +0.0f
            }
            uint32_t bits = 0;
            std::memcpy(&bits, &v, sizeof(bits));
            return bits;
        }

        void HashI64(Kite::SHA256Hasher& hasher, int64_t v) {
            hasher.UpdateU64(static_cast<uint64_t>(v));
        }

        void HashQuantizedVec3(Kite::SHA256Hasher& hasher, const QuantizedVec3& q) {
            HashI64(hasher, q.X);
            HashI64(hasher, q.Y);
            HashI64(hasher, q.Z);
        }

        void HashVec3Quantized(Kite::SHA256Hasher& hasher, const glm::vec3& v) {
            HashQuantizedVec3(hasher, Quantize1mm(v));
        }

        [[nodiscard]] uint64_t DigestToU64(const Kite::SHA256Digest& digest) noexcept {
            uint64_t out = 0;
            for (int i = 0; i < 8; ++i) {
                out |= (static_cast<uint64_t>(digest.Bytes[i]) << (i * 8));
            }
            return out;
        }

        [[nodiscard]] glm::vec3 TransformPoint(const glm::mat4& m, const glm::vec3& p) noexcept {
            const glm::vec4 r = m * glm::vec4(p, 1.0f);
            return glm::vec3(r.x, r.y, r.z);
        }

        [[nodiscard]] uint8_t SanitizeAreaId(uint8_t raw) noexcept {
            return (raw < static_cast<uint8_t>(NavAreaId::MaxAreas))
                ? raw
                : static_cast<uint8_t>(NavAreaId::Walkable);
        }

    } // namespace

    void NavGeometryBuilder::Reset() {
        m_HasClipBounds = false;
        m_ClipMin = glm::vec3(0.0f);
        m_ClipMax = glm::vec3(0.0f);
        m_SurfaceRules.clear();
        m_Triangles.clear();
        m_Modifiers.clear();
        m_OffMeshLinks.clear();
    }

    void NavGeometryBuilder::SetClipBounds(const glm::vec3& clipMin, const glm::vec3& clipMax) {
        m_HasClipBounds = true;
        m_ClipMin = glm::min(clipMin, clipMax);
        m_ClipMax = glm::max(clipMin, clipMax);
    }

    void NavGeometryBuilder::ClearClipBounds() {
        m_HasClipBounds = false;
        m_ClipMin = glm::vec3(0.0f);
        m_ClipMax = glm::vec3(0.0f);
    }

    void NavGeometryBuilder::SetSurfaceAreaRules(std::vector<SurfaceAreaRule> rules) {
        m_SurfaceRules = std::move(rules);
        std::sort(m_SurfaceRules.begin(), m_SurfaceRules.end(),
            [](const SurfaceAreaRule& a, const SurfaceAreaRule& b) {
                if (a.SurfaceTagId != b.SurfaceTagId) {
                    return a.SurfaceTagId < b.SurfaceTagId;
                }
                return static_cast<uint8_t>(a.AreaId) < static_cast<uint8_t>(b.AreaId);
            });
    }

    NavAreaId NavGeometryBuilder::ResolveAreaForSurfaceTag(uint32_t surfaceTagId, NavAreaId fallback) const noexcept {
        for (const auto& rule : m_SurfaceRules) {
            if (rule.SurfaceTagId == surfaceTagId) {
                return static_cast<NavAreaId>(SanitizeAreaId(static_cast<uint8_t>(rule.AreaId)));
            }
        }
        return static_cast<NavAreaId>(SanitizeAreaId(static_cast<uint8_t>(fallback)));
    }

    void NavGeometryBuilder::AppendRawTriangle(const glm::vec3& v0,
                                               const glm::vec3& v1,
                                               const glm::vec3& v2,
                                               uint8_t areaId,
                                               NavGeometrySourceKind source) {
        m_Triangles.push_back(RawTriangle{v0, v1, v2, SanitizeAreaId(areaId), source});
    }

    void NavGeometryBuilder::AppendTriangleSoup(std::span<const glm::vec3> vertices,
                                                std::span<const uint32_t> indices,
                                                const glm::mat4& worldTransform,
                                                uint32_t surfaceTagId,
                                                std::optional<NavAreaId> areaOverride,
                                                NavGeometrySourceKind source) {
        if (vertices.empty() || indices.size() < 3) {
            return;
        }

        const uint8_t area = areaOverride.has_value()
            ? SanitizeAreaId(static_cast<uint8_t>(*areaOverride))
            : static_cast<uint8_t>(ResolveAreaForSurfaceTag(surfaceTagId, NavAreaId::Walkable));

        const bool flipWinding = glm::determinant(glm::mat3(worldTransform)) < 0.0f;
        const size_t triCount = indices.size() / 3;
        m_Triangles.reserve(m_Triangles.size() + triCount);

        for (size_t t = 0; t < triCount; ++t) {
            const uint32_t i0 = indices[t * 3 + 0];
            uint32_t i1 = indices[t * 3 + 1];
            uint32_t i2 = indices[t * 3 + 2];
            if (flipWinding) {
                std::swap(i1, i2);
            }
            if (i0 >= vertices.size() || i1 >= vertices.size() || i2 >= vertices.size()) {
                continue;
            }
            AppendRawTriangle(
                TransformPoint(worldTransform, vertices[i0]),
                TransformPoint(worldTransform, vertices[i1]),
                TransformPoint(worldTransform, vertices[i2]),
                area,
                source);
        }
    }

    void NavGeometryBuilder::AppendTriangleSoup(std::span<const glm::vec3> vertices,
                                                std::span<const uint32_t> indices,
                                                const glm::mat4& worldTransform,
                                                std::span<const uint32_t> perTriangleSurfaceTagIds,
                                                std::span<const uint8_t> perTriangleAreaOverrides,
                                                NavGeometrySourceKind source) {
        if (vertices.empty() || indices.size() < 3) {
            return;
        }

        const bool flipWinding = glm::determinant(glm::mat3(worldTransform)) < 0.0f;
        const size_t triCount = indices.size() / 3;
        m_Triangles.reserve(m_Triangles.size() + triCount);

        for (size_t t = 0; t < triCount; ++t) {
            const uint32_t i0 = indices[t * 3 + 0];
            uint32_t i1 = indices[t * 3 + 1];
            uint32_t i2 = indices[t * 3 + 2];
            if (flipWinding) {
                std::swap(i1, i2);
            }
            if (i0 >= vertices.size() || i1 >= vertices.size() || i2 >= vertices.size()) {
                continue;
            }

            uint8_t area = static_cast<uint8_t>(NavAreaId::Walkable);
            if (t < perTriangleAreaOverrides.size() &&
                perTriangleAreaOverrides[t] != 0xFFu) {
                area = SanitizeAreaId(perTriangleAreaOverrides[t]);
            } else {
                const uint32_t tagId = (t < perTriangleSurfaceTagIds.size()) ? perTriangleSurfaceTagIds[t] : 0u;
                area = static_cast<uint8_t>(ResolveAreaForSurfaceTag(tagId, NavAreaId::Walkable));
            }

            AppendRawTriangle(
                TransformPoint(worldTransform, vertices[i0]),
                TransformPoint(worldTransform, vertices[i1]),
                TransformPoint(worldTransform, vertices[i2]),
                area,
                source);
        }
    }

    void NavGeometryBuilder::AppendBox(const glm::vec3& halfExtents,
                                       const glm::mat4& worldTransform,
                                       uint32_t surfaceTagId,
                                       std::optional<NavAreaId> areaOverride,
                                       NavGeometrySourceKind source) {
        const float hx = std::abs(halfExtents.x);
        const float hy = std::abs(halfExtents.y);
        const float hz = std::abs(halfExtents.z);
        if (hx <= 0.0f || hy <= 0.0f || hz <= 0.0f) {
            return;
        }

        const glm::vec3 verts[8] = {
            {-hx, -hy, -hz}, // 0
            {-hx, -hy, +hz}, // 1
            {+hx, -hy, +hz}, // 2
            {+hx, -hy, -hz}, // 3
            {-hx, +hy, -hz}, // 4
            {-hx, +hy, +hz}, // 5
            {+hx, +hy, +hz}, // 6
            {+hx, +hy, -hz}  // 7
        };

        // All 12 triangles have outward CCW winding under (v1-v0)x(v2-v0).
        const uint32_t idx[36] = {
            4, 5, 6,  4, 6, 7, // +Y
            0, 2, 1,  0, 3, 2, // -Y
            1, 2, 6,  1, 6, 5, // +Z
            3, 0, 4,  3, 4, 7, // -Z
            2, 3, 7,  2, 7, 6, // +X
            0, 1, 5,  0, 5, 4  // -X
        };

        AppendTriangleSoup(verts, idx, worldTransform, surfaceTagId, areaOverride, source);
    }

    void NavGeometryBuilder::AppendPlane(float sizeX,
                                         float sizeZ,
                                         const glm::mat4& worldTransform,
                                         uint32_t surfaceTagId,
                                         std::optional<NavAreaId> areaOverride,
                                         NavGeometrySourceKind source) {
        const float hx = std::abs(sizeX) * 0.5f;
        const float hz = std::abs(sizeZ) * 0.5f;
        if (hx <= 0.0f || hz <= 0.0f) {
            return;
        }

        const glm::vec3 verts[4] = {
            {-hx, 0.0f, -hz},
            {-hx, 0.0f, +hz},
            {+hx, 0.0f, +hz},
            {+hx, 0.0f, -hz}
        };
        const uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
        AppendTriangleSoup(verts, idx, worldTransform, surfaceTagId, areaOverride, source);
    }

    void NavGeometryBuilder::AppendSphere(float radius,
                                          uint32_t stacks,
                                          uint32_t segments,
                                          const glm::mat4& worldTransform,
                                          uint32_t surfaceTagId,
                                          std::optional<NavAreaId> areaOverride,
                                          NavGeometrySourceKind source) {
        const float r = std::abs(radius);
        const uint32_t st = std::max(4u, stacks);
        const uint32_t sg = std::max(6u, segments);
        if (r <= 0.0f) {
            return;
        }

        std::vector<glm::vec3> verts;
        std::vector<uint32_t> idx;
        verts.reserve((st + 1) * (sg + 1));

        for (uint32_t i = 0; i <= st; ++i) {
            const float v = static_cast<float>(i) / static_cast<float>(st);
            const float phi = v * glm::pi<float>();
            const float sinPhi = std::sin(phi);
            const float cosPhi = std::cos(phi);
            for (uint32_t j = 0; j <= sg; ++j) {
                const float u = static_cast<float>(j) / static_cast<float>(sg);
                const float theta = u * glm::two_pi<float>();
                verts.emplace_back(
                    r * sinPhi * std::cos(theta),
                    r * cosPhi,
                    r * sinPhi * std::sin(theta));
            }
        }

        const uint32_t stride = sg + 1;
        for (uint32_t i = 0; i < st; ++i) {
            for (uint32_t j = 0; j < sg; ++j) {
                const uint32_t p00 = i * stride + j;
                const uint32_t p01 = p00 + 1;
                const uint32_t p10 = (i + 1) * stride + j;
                const uint32_t p11 = p10 + 1;
                if (i != 0) {
                    idx.push_back(p10);
                    idx.push_back(p00);
                    idx.push_back(p01);
                }
                if (i + 1 != st) {
                    idx.push_back(p10);
                    idx.push_back(p01);
                    idx.push_back(p11);
                }
            }
        }

        AppendTriangleSoup(verts, idx, worldTransform, surfaceTagId, areaOverride, source);
    }

    void NavGeometryBuilder::AppendCylinder(float radius,
                                            float height,
                                            uint32_t segments,
                                            const glm::mat4& worldTransform,
                                            uint32_t surfaceTagId,
                                            std::optional<NavAreaId> areaOverride,
                                            NavGeometrySourceKind source) {
        const float r = std::abs(radius);
        const float hh = std::abs(height) * 0.5f;
        const uint32_t sg = std::max(6u, segments);
        if (r <= 0.0f || hh <= 0.0f) {
            return;
        }

        std::vector<glm::vec3> verts;
        std::vector<uint32_t> idx;
        verts.reserve(2 + sg * 2);

        const uint32_t topCenter = 0;
        const uint32_t botCenter = 1;
        verts.emplace_back(0.0f, +hh, 0.0f);
        verts.emplace_back(0.0f, -hh, 0.0f);

        for (uint32_t j = 0; j < sg; ++j) {
            const float theta = (static_cast<float>(j) / static_cast<float>(sg)) * glm::two_pi<float>();
            const float x = r * std::cos(theta);
            const float z = r * std::sin(theta);
            verts.emplace_back(x, +hh, z); // 2 + 2*j
            verts.emplace_back(x, -hh, z); // 2 + 2*j + 1
        }

        for (uint32_t j = 0; j < sg; ++j) {
            const uint32_t next = (j + 1) % sg;
            const uint32_t t0 = 2 + j * 2;
            const uint32_t b0 = t0 + 1;
            const uint32_t t1 = 2 + next * 2;
            const uint32_t b1 = t1 + 1;

            // Side quad (outward radial)
            idx.push_back(b0); idx.push_back(t0); idx.push_back(t1);
            idx.push_back(b0); idx.push_back(t1); idx.push_back(b1);

            // Top cap (+Y)
            idx.push_back(topCenter); idx.push_back(t1); idx.push_back(t0);

            // Bottom cap (-Y)
            idx.push_back(botCenter); idx.push_back(b0); idx.push_back(b1);
        }

        AppendTriangleSoup(verts, idx, worldTransform, surfaceTagId, areaOverride, source);
    }

    void NavGeometryBuilder::AppendCapsule(float radius,
                                           float halfCylinderHeight,
                                           uint32_t segments,
                                           const glm::mat4& worldTransform,
                                           uint32_t surfaceTagId,
                                           std::optional<NavAreaId> areaOverride,
                                           NavGeometrySourceKind source) {
        const float r = std::abs(radius);
        const float hh = std::max(0.0f, halfCylinderHeight);
        const uint32_t sg = std::max(6u, segments);
        if (r <= 0.0f) {
            return;
        }

        const uint32_t hemiStacks = std::max(3u, sg / 4u);
        std::vector<glm::vec3> verts;
        std::vector<uint32_t> idx;

        auto pushRing = [&](float yOffset, float sinPhi, float cosPhi) {
            for (uint32_t j = 0; j <= sg; ++j) {
                const float theta = (static_cast<float>(j) / static_cast<float>(sg)) * glm::two_pi<float>();
                verts.emplace_back(
                    r * sinPhi * std::cos(theta),
                    yOffset + r * cosPhi,
                    r * sinPhi * std::sin(theta));
            }
        };

        // Top hemisphere [0 .. hemiStacks]
        for (uint32_t i = 0; i <= hemiStacks; ++i) {
            const float phi = (static_cast<float>(i) / static_cast<float>(hemiStacks)) * glm::half_pi<float>();
            pushRing(+hh, std::sin(phi), std::cos(phi));
        }
        // Bottom hemisphere [0 .. hemiStacks]
        for (uint32_t i = 0; i <= hemiStacks; ++i) {
            const float phi = glm::half_pi<float>() +
                              (static_cast<float>(i) / static_cast<float>(hemiStacks)) * glm::half_pi<float>();
            pushRing(-hh, std::sin(phi), std::cos(phi));
        }

        const uint32_t totalRings = 2u * (hemiStacks + 1u);
        const uint32_t stride = sg + 1u;
        for (uint32_t i = 0; i + 1 < totalRings; ++i) {
            for (uint32_t j = 0; j < sg; ++j) {
                const uint32_t p00 = i * stride + j;
                const uint32_t p01 = p00 + 1;
                const uint32_t p10 = (i + 1) * stride + j;
                const uint32_t p11 = p10 + 1;
                if (i != 0) {
                    idx.push_back(p10);
                    idx.push_back(p00);
                    idx.push_back(p01);
                }
                if (i + 2 != totalRings) {
                    idx.push_back(p10);
                    idx.push_back(p01);
                    idx.push_back(p11);
                }
            }
        }

        AppendTriangleSoup(verts, idx, worldTransform, surfaceTagId, areaOverride, source);
    }

    void NavGeometryBuilder::AppendCone(float radius,
                                        float height,
                                        uint32_t segments,
                                        const glm::mat4& worldTransform,
                                        uint32_t surfaceTagId,
                                        std::optional<NavAreaId> areaOverride,
                                        NavGeometrySourceKind source) {
        const float r = std::abs(radius);
        const float hh = std::abs(height) * 0.5f;
        const uint32_t sg = std::max(6u, segments);
        if (r <= 0.0f || hh <= 0.0f) {
            return;
        }

        std::vector<glm::vec3> verts;
        std::vector<uint32_t> idx;
        verts.reserve(2 + sg);

        const uint32_t apex = 0;
        const uint32_t botCenter = 1;
        verts.emplace_back(0.0f, +hh, 0.0f);
        verts.emplace_back(0.0f, -hh, 0.0f);

        for (uint32_t j = 0; j < sg; ++j) {
            const float theta = (static_cast<float>(j) / static_cast<float>(sg)) * glm::two_pi<float>();
            verts.emplace_back(r * std::cos(theta), -hh, r * std::sin(theta));
        }

        for (uint32_t j = 0; j < sg; ++j) {
            const uint32_t b0 = 2 + j;
            const uint32_t b1 = 2 + ((j + 1) % sg);

            // Side face
            idx.push_back(b0); idx.push_back(apex); idx.push_back(b1);
            // Bottom cap (-Y)
            idx.push_back(botCenter); idx.push_back(b0); idx.push_back(b1);
        }

        AppendTriangleSoup(verts, idx, worldTransform, surfaceTagId, areaOverride, source);
    }

    void NavGeometryBuilder::AppendBuiltinMesh(Kite::BuiltinMeshId id,
                                               const glm::mat4& worldTransform,
                                               uint32_t surfaceTagId,
                                               std::optional<NavAreaId> areaOverride,
                                               NavGeometrySourceKind source) {
        const Kite::BuiltinMeshDefinition* def = Kite::GetBuiltinMeshDefinition(id);
        if (!def) {
            return;
        }

        switch (id) {
            case Kite::BuiltinMeshId::Cube:
                AppendBox(glm::vec3(def->Size * 0.5f), worldTransform, surfaceTagId, areaOverride, source);
                break;
            case Kite::BuiltinMeshId::Sphere:
                // Use navigation-appropriate tessellation instead of 64x128 specular sphere.
                AppendSphere(def->Radius, 12u, 16u, worldTransform, surfaceTagId, areaOverride, source);
                break;
            case Kite::BuiltinMeshId::Cylinder:
                AppendCylinder(def->Radius, def->Height, std::min(def->Segments, 16u), worldTransform, surfaceTagId, areaOverride, source);
                break;
            case Kite::BuiltinMeshId::Cone:
                AppendCone(def->Radius, def->Height, std::min(def->Segments, 16u), worldTransform, surfaceTagId, areaOverride, source);
                break;
            case Kite::BuiltinMeshId::Plane:
                AppendPlane(def->Size, def->Size, worldTransform, surfaceTagId, areaOverride, source);
                break;
            default:
                break;
        }
    }

    void NavGeometryBuilder::AppendModifier(const NavModifierInput& modifier) {
        NavModifierInput clean = modifier;
        clean.AreaId = static_cast<NavAreaId>(SanitizeAreaId(static_cast<uint8_t>(modifier.AreaId)));
        m_Modifiers.push_back(clean);
    }

    void NavGeometryBuilder::AppendOffMeshLink(const NavOffMeshLinkInput& link) {
        NavOffMeshLinkInput clean = link;
        clean.AreaId = static_cast<NavAreaId>(SanitizeAreaId(static_cast<uint8_t>(link.AreaId)));
        m_OffMeshLinks.push_back(clean);
    }

    NavGeometryInput NavGeometryBuilder::Finalize(std::span<const NavAgentProfile> profiles,
                                                  std::span<const float> areaCosts) const {
        NavGeometryInput out;

        std::vector<CanonicalTri> canonTris;
        canonTris.reserve(m_Triangles.size());

        const int64_t clipMinX = QuantizeFloat1mm(m_ClipMin.x);
        const int64_t clipMinY = QuantizeFloat1mm(m_ClipMin.y);
        const int64_t clipMinZ = QuantizeFloat1mm(m_ClipMin.z);
        const int64_t clipMaxX = QuantizeFloat1mm(m_ClipMax.x);
        const int64_t clipMaxY = QuantizeFloat1mm(m_ClipMax.y);
        const int64_t clipMaxZ = QuantizeFloat1mm(m_ClipMax.z);

        bool anyExternalGeom = false;
        for (const auto& tri : m_Triangles) {
            if (!std::isfinite(tri.V0.x) || !std::isfinite(tri.V0.y) || !std::isfinite(tri.V0.z) ||
                !std::isfinite(tri.V1.x) || !std::isfinite(tri.V1.y) || !std::isfinite(tri.V1.z) ||
                !std::isfinite(tri.V2.x) || !std::isfinite(tri.V2.y) || !std::isfinite(tri.V2.z)) {
                continue;
            }

            QuantizedVec3 q0 = Quantize1mm(tri.V0);
            QuantizedVec3 q1 = Quantize1mm(tri.V1);
            QuantizedVec3 q2 = Quantize1mm(tri.V2);

            if (q0 == q1 || q1 == q2 || q2 == q0) {
                continue;
            }

            // Reject collinear degenerate triangles after 1 mm quantization.
            const glm::dvec3 d0{static_cast<double>(q1.X - q0.X), static_cast<double>(q1.Y - q0.Y), static_cast<double>(q1.Z - q0.Z)};
            const glm::dvec3 d1{static_cast<double>(q2.X - q0.X), static_cast<double>(q2.Y - q0.Y), static_cast<double>(q2.Z - q0.Z)};
            const glm::dvec3 cross = glm::cross(d0, d1);
            if (glm::dot(cross, cross) <= 0.5) {
                continue;
            }

            if (m_HasClipBounds) {
                const int64_t triMinX = std::min({q0.X, q1.X, q2.X});
                const int64_t triMinY = std::min({q0.Y, q1.Y, q2.Y});
                const int64_t triMinZ = std::min({q0.Z, q1.Z, q2.Z});
                const int64_t triMaxX = std::max({q0.X, q1.X, q2.X});
                const int64_t triMaxY = std::max({q0.Y, q1.Y, q2.Y});
                const int64_t triMaxZ = std::max({q0.Z, q1.Z, q2.Z});
                if (triMaxX < clipMinX || triMinX > clipMaxX ||
                    triMaxY < clipMinY || triMinY > clipMaxY ||
                    triMaxZ < clipMinZ || triMinZ > clipMaxZ) {
                    continue;
                }
            }

            // Cyclic rotation to smallest quantized vertex preserves CCW orientation cleanly.
            if (q1 < q0 && !(q2 < q1)) {
                std::tie(q0, q1, q2) = std::make_tuple(q1, q2, q0);
            } else if (q2 < q0 && q2 < q1) {
                std::tie(q0, q1, q2) = std::make_tuple(q2, q0, q1);
            }

            if (tri.Source == NavGeometrySourceKind::ExternalProvider) {
                anyExternalGeom = true;
            }

            canonTris.push_back(CanonicalTri{
                q0, q1, q2,
                SanitizeAreaId(tri.AreaId),
                static_cast<uint8_t>(tri.Source)
            });
        }

        std::sort(canonTris.begin(), canonTris.end());

        // Deduplicate quantized vertices into a canonical sorted vertex table.
        std::vector<QuantizedVec3> uniqueVerts;
        uniqueVerts.reserve(canonTris.size() * 3);
        for (const auto& ct : canonTris) {
            uniqueVerts.push_back(ct.Q0);
            uniqueVerts.push_back(ct.Q1);
            uniqueVerts.push_back(ct.Q2);
        }
        std::sort(uniqueVerts.begin(), uniqueVerts.end());
        uniqueVerts.erase(std::unique(uniqueVerts.begin(), uniqueVerts.end()), uniqueVerts.end());

        out.Vertices.reserve(uniqueVerts.size() * 3);
        for (const auto& q : uniqueVerts) {
            const glm::vec3 v = Dequantize1mm(q);
            out.Vertices.push_back(v.x);
            out.Vertices.push_back(v.y);
            out.Vertices.push_back(v.z);
        }

        auto findVertIndex = [&uniqueVerts](const QuantizedVec3& q) noexcept -> int32_t {
            const auto it = std::lower_bound(uniqueVerts.begin(), uniqueVerts.end(), q);
            return static_cast<int32_t>(std::distance(uniqueVerts.begin(), it));
        };

        out.Indices.reserve(canonTris.size() * 3);
        out.TriangleAreas.reserve(canonTris.size());

        Kite::SHA256Hasher sceneHasher;
        Kite::SHA256Hasher externalHasher;
        if (m_HasClipBounds) {
            sceneHasher.UpdateU32(1u);
            HashVec3Quantized(sceneHasher, m_ClipMin);
            HashVec3Quantized(sceneHasher, m_ClipMax);
        } else {
            sceneHasher.UpdateU32(0u);
        }

        for (const auto& ct : canonTris) {
            out.Indices.push_back(findVertIndex(ct.Q0));
            out.Indices.push_back(findVertIndex(ct.Q1));
            out.Indices.push_back(findVertIndex(ct.Q2));
            out.TriangleAreas.push_back(ct.AreaId);

            Kite::SHA256Hasher& h = (ct.SourceKind == static_cast<uint8_t>(NavGeometrySourceKind::ExternalProvider))
                ? externalHasher
                : sceneHasher;
            HashQuantizedVec3(h, ct.Q0);
            HashQuantizedVec3(h, ct.Q1);
            HashQuantizedVec3(h, ct.Q2);
            h.Update(&ct.AreaId, 1);
        }

        // Canonical sort for Modifiers and OffMeshLinks so order of registration never changes output.
        out.Modifiers = m_Modifiers;
        std::sort(out.Modifiers.begin(), out.Modifiers.end(),
            [](const NavModifierInput& a, const NavModifierInput& b) {
                const uint8_t sA = static_cast<uint8_t>(a.Shape);
                const uint8_t sB = static_cast<uint8_t>(b.Shape);
                const uint8_t aA = static_cast<uint8_t>(a.AreaId);
                const uint8_t aB = static_cast<uint8_t>(b.AreaId);
                return std::tie(a.FromExternalProvider, a.Priority, sA, aA, a.AgentTypeMask,
                                a.Center.x, a.Center.y, a.Center.z,
                                a.HalfExtents.x, a.HalfExtents.y, a.HalfExtents.z,
                                a.YawRadians, a.Radius, a.Height) <
                       std::tie(b.FromExternalProvider, b.Priority, sB, aB, b.AgentTypeMask,
                                b.Center.x, b.Center.y, b.Center.z,
                                b.HalfExtents.x, b.HalfExtents.y, b.HalfExtents.z,
                                b.YawRadians, b.Radius, b.Height);
            });

        out.OffMeshLinks = m_OffMeshLinks;
        std::sort(out.OffMeshLinks.begin(), out.OffMeshLinks.end(),
            [](const NavOffMeshLinkInput& a, const NavOffMeshLinkInput& b) {
                const uint8_t aA = static_cast<uint8_t>(a.AreaId);
                const uint8_t aB = static_cast<uint8_t>(b.AreaId);
                return std::tie(a.UserId, aA, a.Bidirectional, a.AgentTypeMask, a.Radius,
                                a.Start.x, a.Start.y, a.Start.z,
                                a.End.x, a.End.y, a.End.z) <
                       std::tie(b.UserId, aB, b.Bidirectional, b.AgentTypeMask, b.Radius,
                                b.Start.x, b.Start.y, b.Start.z,
                                b.End.x, b.End.y, b.End.z);
            });

        // External provider modifiers go into ExternalProviderHash; scene modifiers/links/rules/profiles go into ConfigAndLinksHash.
        Kite::SHA256Hasher configHasher;
        for (const auto& mod : out.Modifiers) {
            if (mod.FromExternalProvider) {
                anyExternalGeom = true;
            }
            Kite::SHA256Hasher& mh = mod.FromExternalProvider ? externalHasher : configHasher;
            mh.UpdateU32(static_cast<uint32_t>(mod.Shape));
            HashVec3Quantized(mh, mod.Center);
            HashVec3Quantized(mh, mod.HalfExtents);
            HashI64(mh, QuantizeFloat1mm(mod.YawRadians));
            HashI64(mh, QuantizeFloat1mm(mod.Radius));
            HashI64(mh, QuantizeFloat1mm(mod.Height));
            const uint8_t areaByte = static_cast<uint8_t>(mod.AreaId);
            mh.Update(&areaByte, 1);
            mh.UpdateU32(static_cast<uint32_t>(mod.Priority));
            mh.UpdateU32(mod.AgentTypeMask);
        }

        // Canonicalize profile order by AgentTypeId for hashing.
        std::vector<NavAgentProfile> sortedProfiles(profiles.begin(), profiles.end());
        std::sort(sortedProfiles.begin(), sortedProfiles.end(),
            [](const NavAgentProfile& a, const NavAgentProfile& b) {
                return std::tie(a.AgentTypeId, a.Name) < std::tie(b.AgentTypeId, b.Name);
            });

        configHasher.UpdateU32(static_cast<uint32_t>(sortedProfiles.size()));
        for (const auto& p : sortedProfiles) {
            configHasher.UpdateU32(p.AgentTypeId);
            configHasher.UpdateLengthFramed(p.Name);
            configHasher.UpdateU32(FloatBits(p.Radius));
            configHasher.UpdateU32(FloatBits(p.Height));
            configHasher.UpdateU32(FloatBits(p.MaxClimb));
            configHasher.UpdateU32(FloatBits(p.MaxSlopeDeg));
            configHasher.UpdateU32(FloatBits(p.CellSize));
            configHasher.UpdateU32(FloatBits(p.CellHeight));
            configHasher.UpdateU32(static_cast<uint32_t>(p.TileSizeVoxels));
            configHasher.UpdateU32(p.MaxTiles);
            configHasher.UpdateU32(p.MaxPolysPerTile);
            configHasher.UpdateU32(p.MaxAgents);
            configHasher.UpdateU32(p.MaxLayersPerTile);
            configHasher.UpdateU32(p.MaxObstacles);
            configHasher.UpdateU32(FloatBits(p.MaxSimplificationError));
            configHasher.UpdateU32(static_cast<uint32_t>(p.MinRegionArea));
            configHasher.UpdateU32(static_cast<uint32_t>(p.MergeRegionArea));
            configHasher.UpdateU32(FloatBits(p.DetailSampleDist));
            configHasher.UpdateU32(FloatBits(p.DetailSampleMaxError));
        }

        configHasher.UpdateU32(static_cast<uint32_t>(areaCosts.size()));
        for (float cost : areaCosts) {
            configHasher.UpdateU32(FloatBits(cost));
        }

        configHasher.UpdateU32(static_cast<uint32_t>(m_SurfaceRules.size()));
        for (const auto& rule : m_SurfaceRules) {
            configHasher.UpdateU32(rule.SurfaceTagId);
            const uint8_t areaByte = static_cast<uint8_t>(rule.AreaId);
            configHasher.Update(&areaByte, 1);
        }

        configHasher.UpdateU32(static_cast<uint32_t>(out.OffMeshLinks.size()));
        for (const auto& link : out.OffMeshLinks) {
            HashVec3Quantized(configHasher, link.Start);
            HashVec3Quantized(configHasher, link.End);
            HashI64(configHasher, QuantizeFloat1mm(link.Radius));
            const uint8_t bidir = link.Bidirectional ? 1u : 0u;
            const uint8_t areaByte = static_cast<uint8_t>(link.AreaId);
            configHasher.Update(&bidir, 1);
            configHasher.Update(&areaByte, 1);
            configHasher.UpdateU32(link.UserId);
            configHasher.UpdateU32(link.AgentTypeMask);
        }

        out.HasExternalProviders = anyExternalGeom;
        out.SceneGeometryHash = DigestToU64(sceneHasher.Finalize());
        out.ExternalProviderHash = anyExternalGeom ? DigestToU64(externalHasher.Finalize()) : 0ull;
        out.ConfigAndLinksHash = DigestToU64(configHasher.Finalize());

        if (m_HasClipBounds) {
            out.BoundsMin = m_ClipMin;
            out.BoundsMax = m_ClipMax;
        } else if (!uniqueVerts.empty()) {
            glm::vec3 bmin = Dequantize1mm(uniqueVerts[0]);
            glm::vec3 bmax = bmin;
            for (size_t i = 1; i < uniqueVerts.size(); ++i) {
                const glm::vec3 p = Dequantize1mm(uniqueVerts[i]);
                bmin = glm::min(bmin, p);
                bmax = glm::max(bmax, p);
            }
            out.BoundsMin = bmin;
            out.BoundsMax = bmax;
        }

        return out;
    }

} // namespace Kite::Navigation
