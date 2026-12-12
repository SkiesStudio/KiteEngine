#pragma once

#include <Kite/Export.hpp>
#include <Kite/UUID.hpp>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <array>
#include <span>
#include <unordered_map>
#include <vector>

namespace Kite {

    struct SpatialBounds {
        glm::vec3 Min{};
        glm::vec3 Max{};
    };

    struct SpatialEntity {
        entt::entity Handle = entt::null;
        UUID StableID{0};
        glm::vec3 Position{};
        SpatialBounds Bounds;
        glm::dvec3 PositionD{ 0.0 };
        bool UseDoublePosition = false;

        glm::dvec3 EffectivePositionD() const noexcept {
            return UseDoublePosition ? PositionD : glm::dvec3(Position);
        }
    };

    // Planes face inward in the camera-relative frame at Origin. A missing
    // volume is unbounded. A bit can name a view or a family of consumers.
    struct SpatialView {
        uint32_t Mask = 0;
        glm::dvec3 Origin{};
        std::array<glm::dvec4, 6> Planes{};
        KITE_API static SpatialView FromClipZO(uint32_t mask, const glm::dmat4& clip, glm::dvec3 origin);
    };

    // Frame-local presentation bounds. Entries stay in extraction order.
    struct SpatialMeshEntry {
        SpatialBounds Bounds;
        uint32_t Mask = 0;
        uint32_t Next = UINT32_MAX;
    };
    struct SpatialMeshBucket {
        SpatialBounds Bounds;
        uint32_t Head = UINT32_MAX;
    };

    class SceneSpatialGrid {
    public:
        KITE_API explicit SceneSpatialGrid(float cellSize = 64.0f);

        KITE_API void Upsert(const SpatialEntity& entity);
        KITE_API void Remove(entt::entity entity);
        KITE_API void Clear();

        // Closed radius test against the center of each entity.
        KITE_API void QueryRadius(const glm::vec3& center, float radius, std::vector<SpatialEntity>& output) const;
        KITE_API void QueryRadiusD(const glm::dvec3& centerD, double radius, std::vector<SpatialEntity>& output) const;
        // Closed radius test along the swept segment [start, end] against entity centers.
        KITE_API void QuerySegmentRadius(const glm::vec3& start, const glm::vec3& end, float radius,
            std::vector<SpatialEntity>& output) const;
        // Inward-facing world-space planes and a finite world-space enclosing box.
        KITE_API void QueryFrustum(const SpatialBounds& enclosingBox, std::span<const glm::vec4> planes,
            std::vector<SpatialEntity>& output) const;

        // This scratch grid indexes presentation poses without republishing
        // interpolated positions to the simulation's fixed-tick spatial index.
        KITE_API static uint32_t QueryViewMask(const SpatialBounds& bounds, glm::dvec3 origin,
            std::span<const SpatialView> views, uint32_t wanted = UINT32_MAX);
        KITE_API static void GatherViewMasks(std::span<SpatialMeshEntry> entries,
            std::span<SpatialMeshBucket> buckets, glm::dvec3 origin, std::span<const SpatialView> views);

        size_t GetEntityCount() const { return m_Locations.size(); }
        uint64_t GetRevision() const { return m_Revision; }
        KITE_API glm::vec3 GetMaximumExtent() const;

    private:
        struct CellHash {
            KITE_API size_t operator()(const glm::ivec3& cell) const noexcept;
        };

        struct Location {
            glm::ivec3 Cell{};
            size_t Index = 0;
        };

        KITE_API static glm::dvec3 ComputeExtent(const SpatialEntity& entity);
        KITE_API void RecomputeMaximumExtentIfDirty() const;
        KITE_API glm::ivec3 FindCell(const glm::dvec3& position) const;
        KITE_API void RemoveFromCell(Location location);
        template<typename Visitor>
        void VisitCells(const glm::dvec3& minimum, const glm::dvec3& maximum, Visitor&& visit) const;

        float m_CellSize;
        std::unordered_map<glm::ivec3, std::vector<SpatialEntity>, CellHash> m_Cells;
        std::unordered_map<entt::entity, Location> m_Locations;
        mutable glm::dvec3 m_MaximumExtent{};
        mutable bool m_ExtentDirty = false;
        uint64_t m_Revision = 0;
    };

}
