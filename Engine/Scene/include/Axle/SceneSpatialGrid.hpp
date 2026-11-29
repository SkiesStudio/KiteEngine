#pragma once

#include <Axle/UUID.hpp>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <span>
#include <unordered_map>
#include <vector>

namespace Axle {

    struct SpatialBounds {
        glm::vec3 Min{};
        glm::vec3 Max{};
    };

    struct SpatialEntity {
        entt::entity Handle = entt::null;
        UUID StableID{0};
        glm::vec3 Position{};
        SpatialBounds Bounds;
    };

    class SceneSpatialGrid {
    public:
        explicit SceneSpatialGrid(float cellSize = 64.0f);

        void Upsert(const SpatialEntity& entity);
        void Remove(entt::entity entity);
        void Clear();

        // Closed radius test against the center of each entity.
        void QueryRadius(const glm::vec3& center, float radius, std::vector<SpatialEntity>& output) const;
        // Closed radius test along the swept segment [start, end] against entity centers.
        void QuerySegmentRadius(const glm::vec3& start, const glm::vec3& end, float radius,
            std::vector<SpatialEntity>& output) const;
        // Inward-facing world-space planes and a finite world-space enclosing box.
        void QueryFrustum(const SpatialBounds& enclosingBox, std::span<const glm::vec4> planes,
            std::vector<SpatialEntity>& output) const;

        size_t GetEntityCount() const { return m_Locations.size(); }
        uint64_t GetRevision() const { return m_Revision; }
        glm::vec3 GetMaximumExtent() const;

    private:
        struct CellHash {
            size_t operator()(const glm::ivec3& cell) const noexcept;
        };

        struct Location {
            glm::ivec3 Cell{};
            size_t Index = 0;
        };

        static glm::dvec3 ComputeExtent(const SpatialEntity& entity);
        void RecomputeMaximumExtentIfDirty() const;
        glm::ivec3 FindCell(const glm::dvec3& position) const;
        void RemoveFromCell(Location location);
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
