#pragma once
#include <Kite/BuiltinMesh.hpp>
#include <Kite/Export.hpp>
#include <Kite/Navigation/NavTypes.hpp>

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace Kite::Navigation {

    enum class NavGeometrySourceKind : uint8_t {
        Scene = 0,
        ExternalProvider = 1
    };

    struct NavGeometryInput {
        /// Quantized (1 mm grid) world-space vertex positions packed as (x, y, z).
        std::vector<float> Vertices;
        /// Canonical CCW triangle vertex indices packed as (i0, i1, i2).
        std::vector<int32_t> Indices;
        /// Per-triangle walkable/surface NavAreaId (0..63).
        std::vector<uint8_t> TriangleAreas;

        std::vector<NavModifierInput> Modifiers;
        std::vector<NavOffMeshLinkInput> OffMeshLinks;

        glm::vec3 BoundsMin{0.0f};
        glm::vec3 BoundsMax{0.0f};
        bool HasExternalProviders = false;

        uint64_t SceneGeometryHash = 0;
        uint64_t ExternalProviderHash = 0;
        uint64_t ConfigAndLinksHash = 0;

        [[nodiscard]] size_t GetTriangleCount() const noexcept { return Indices.size() / 3; }
        [[nodiscard]] size_t GetVertexCount() const noexcept { return Vertices.size() / 3; }
    };

    class KITE_API NavGeometryBuilder {
    public:
        void Reset();

        void SetClipBounds(const glm::vec3& clipMin, const glm::vec3& clipMax);
        void ClearClipBounds();

        void SetSurfaceAreaRules(std::vector<SurfaceAreaRule> rules);
        [[nodiscard]] NavAreaId ResolveAreaForSurfaceTag(uint32_t surfaceTagId,
                                                           NavAreaId fallback = NavAreaId::Walkable) const noexcept;

        void AppendTriangleSoup(std::span<const glm::vec3> vertices,
                                std::span<const uint32_t> indices,
                                const glm::mat4& worldTransform,
                                uint32_t surfaceTagId = 0,
                                std::optional<NavAreaId> areaOverride = std::nullopt,
                                NavGeometrySourceKind source = NavGeometrySourceKind::Scene);

        void AppendTriangleSoup(std::span<const glm::vec3> vertices,
                                std::span<const uint32_t> indices,
                                const glm::mat4& worldTransform,
                                std::span<const uint32_t> perTriangleSurfaceTagIds,
                                std::span<const uint8_t> perTriangleAreaOverrides,
                                NavGeometrySourceKind source = NavGeometrySourceKind::Scene);

        void AppendBox(const glm::vec3& halfExtents,
                       const glm::mat4& worldTransform,
                       uint32_t surfaceTagId = 0,
                       std::optional<NavAreaId> areaOverride = std::nullopt,
                       NavGeometrySourceKind source = NavGeometrySourceKind::Scene);

        void AppendPlane(float sizeX,
                         float sizeZ,
                         const glm::mat4& worldTransform,
                         uint32_t surfaceTagId = 0,
                         std::optional<NavAreaId> areaOverride = std::nullopt,
                         NavGeometrySourceKind source = NavGeometrySourceKind::Scene);

        void AppendSphere(float radius,
                          uint32_t stacks,
                          uint32_t segments,
                          const glm::mat4& worldTransform,
                          uint32_t surfaceTagId = 0,
                          std::optional<NavAreaId> areaOverride = std::nullopt,
                          NavGeometrySourceKind source = NavGeometrySourceKind::Scene);

        void AppendCylinder(float radius,
                            float height,
                            uint32_t segments,
                            const glm::mat4& worldTransform,
                            uint32_t surfaceTagId = 0,
                            std::optional<NavAreaId> areaOverride = std::nullopt,
                            NavGeometrySourceKind source = NavGeometrySourceKind::Scene);

        void AppendCapsule(float radius,
                           float halfCylinderHeight,
                           uint32_t segments,
                           const glm::mat4& worldTransform,
                           uint32_t surfaceTagId = 0,
                           std::optional<NavAreaId> areaOverride = std::nullopt,
                           NavGeometrySourceKind source = NavGeometrySourceKind::Scene);

        void AppendCone(float radius,
                        float height,
                        uint32_t segments,
                        const glm::mat4& worldTransform,
                        uint32_t surfaceTagId = 0,
                        std::optional<NavAreaId> areaOverride = std::nullopt,
                        NavGeometrySourceKind source = NavGeometrySourceKind::Scene);

        void AppendBuiltinMesh(Kite::BuiltinMeshId id,
                               const glm::mat4& worldTransform,
                               uint32_t surfaceTagId = 0,
                               std::optional<NavAreaId> areaOverride = std::nullopt,
                               NavGeometrySourceKind source = NavGeometrySourceKind::Scene);

        void AppendModifier(const NavModifierInput& modifier);
        void AppendOffMeshLink(const NavOffMeshLinkInput& link);

        [[nodiscard]] NavGeometryInput Finalize(std::span<const NavAgentProfile> profiles = {},
                                                std::span<const float> areaCosts = {}) const;

    private:
        struct RawTriangle {
            glm::vec3 V0{0.0f};
            glm::vec3 V1{0.0f};
            glm::vec3 V2{0.0f};
            uint8_t AreaId = static_cast<uint8_t>(NavAreaId::Walkable);
            NavGeometrySourceKind Source = NavGeometrySourceKind::Scene;
        };

        void AppendRawTriangle(const glm::vec3& v0,
                               const glm::vec3& v1,
                               const glm::vec3& v2,
                               uint8_t areaId,
                               NavGeometrySourceKind source);

        bool m_HasClipBounds = false;
        glm::vec3 m_ClipMin{0.0f};
        glm::vec3 m_ClipMax{0.0f};
        std::vector<SurfaceAreaRule> m_SurfaceRules;
        std::vector<RawTriangle> m_Triangles;
        std::vector<NavModifierInput> m_Modifiers;
        std::vector<NavOffMeshLinkInput> m_OffMeshLinks;
    };

} // namespace Kite::Navigation
