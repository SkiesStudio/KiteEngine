#include <Axle/SceneSpatialGrid.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace Axle {
    namespace {
        bool IsFinite(const glm::vec3& value) {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        bool IsValidBounds(const SpatialBounds& bounds) {
            return IsFinite(bounds.Min) && IsFinite(bounds.Max) && glm::all(glm::lessThanEqual(bounds.Min, bounds.Max));
        }

        void SortCandidates(std::vector<SpatialEntity>& candidates) {
            std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
                return std::pair{static_cast<uint64_t>(a.StableID), a.Handle} <
                       std::pair{static_cast<uint64_t>(b.StableID), b.Handle};
            });
        }
    }

    SceneSpatialGrid::SceneSpatialGrid(float cellSize) : m_CellSize(cellSize) {
        if (!std::isfinite(cellSize) || cellSize <= 0.0f) {
            throw std::invalid_argument("Spatial grid cell size must be finite and positive");
        }
    }

    size_t SceneSpatialGrid::CellHash::operator()(const glm::ivec3& cell) const noexcept {
        size_t hash = std::hash<int>{}(cell.x);
        for (int coordinate : {cell.y, cell.z}) {
            hash ^= std::hash<int>{}(coordinate) + 0x9e3779b9u + (hash << 6) + (hash >> 2);
        }
        return hash;
    }

    glm::ivec3 SceneSpatialGrid::FindCell(const glm::dvec3& position) const {
        const auto cell = glm::floor(position / static_cast<double>(m_CellSize));
        return glm::ivec3(glm::clamp(cell,
            glm::dvec3(std::numeric_limits<int>::min()), glm::dvec3(std::numeric_limits<int>::max())));
    }

    void SceneSpatialGrid::Upsert(const SpatialEntity& entity) {
        if (entity.Handle == entt::null) return;
        if (!IsFinite(entity.Position) || !IsValidBounds(entity.Bounds)) {
            Remove(entity.Handle);
            return;
        }
        const auto cell = FindCell(entity.Position);
        const auto existing = m_Locations.find(entity.Handle);
        if (existing != m_Locations.end() && existing->second.Cell == cell) {
            auto& entry = m_Cells.at(cell)[existing->second.Index];
            if (entry.Position == entity.Position && entry.StableID == entity.StableID &&
                entry.Bounds.Min == entity.Bounds.Min && entry.Bounds.Max == entity.Bounds.Max) return;
            entry = entity;
        } else {
            auto& bucket = m_Cells[cell];
            try {
                bucket.push_back(entity);
            } catch (...) {
                if (bucket.empty()) m_Cells.erase(cell);
                throw;
            }
            const Location location{cell, bucket.size() - 1};
            if (existing != m_Locations.end()) {
                RemoveFromCell(existing->second);
                existing->second = location;
            } else {
                try {
                    m_Locations.emplace(entity.Handle, location);
                } catch (...) {
                    bucket.pop_back();
                    if (bucket.empty()) m_Cells.erase(cell);
                    throw;
                }
            }
        }
        const glm::dvec3 position(entity.Position);
        m_MaximumExtent = glm::max(m_MaximumExtent, glm::max(
            glm::abs(glm::dvec3(entity.Bounds.Min) - position),
            glm::abs(glm::dvec3(entity.Bounds.Max) - position)));
        ++m_Revision;
    }

    void SceneSpatialGrid::RemoveFromCell(Location location) {
        const auto cell = m_Cells.find(location.Cell);
        auto& bucket = cell->second;
        if (location.Index + 1 != bucket.size()) {
            bucket[location.Index] = std::move(bucket.back());
            m_Locations.at(bucket[location.Index].Handle).Index = location.Index;
        }
        bucket.pop_back();
        if (bucket.empty()) m_Cells.erase(cell);
    }

    void SceneSpatialGrid::Remove(entt::entity entity) {
        const auto existing = m_Locations.find(entity);
        if (existing == m_Locations.end()) return;
        RemoveFromCell(existing->second);
        m_Locations.erase(existing);
        ++m_Revision;
    }

    void SceneSpatialGrid::Clear() {
        if (!m_Locations.empty()) ++m_Revision;
        m_Cells.clear();
        m_Locations.clear();
        m_MaximumExtent = glm::dvec3(0.0);
    }

    template<typename Visitor>
    void SceneSpatialGrid::VisitCells(const glm::dvec3& minimum, const glm::dvec3& maximum, Visitor&& visit) const {
        const auto lower = FindCell(minimum);
        const auto upper = FindCell(maximum);
        const glm::dvec3 span = glm::dvec3(upper) - glm::dvec3(lower) + 1.0;
        // Large queries visit occupied cells rather than enumerating empty space.
        if (span.x * span.y * span.z > 1000000.0) {
            for (const auto& [cell, bucket] : m_Cells) {
                if (glm::all(glm::greaterThanEqual(cell, lower)) && glm::all(glm::lessThanEqual(cell, upper))) {
                    for (const auto& entity : bucket) visit(entity);
                }
            }
            return;
        }
        for (int64_t x = lower.x; x <= upper.x; ++x) {
            for (int64_t y = lower.y; y <= upper.y; ++y) {
                for (int64_t z = lower.z; z <= upper.z; ++z) {
                    const auto found = m_Cells.find({static_cast<int>(x), static_cast<int>(y), static_cast<int>(z)});
                    if (found != m_Cells.end()) {
                        for (const auto& entity : found->second) visit(entity);
                    }
                }
            }
        }
    }

    void SceneSpatialGrid::QueryRadius(const glm::vec3& center, float radius,
        std::vector<SpatialEntity>& output) const {
        output.clear();
        if (!IsFinite(center) || !std::isfinite(radius) || radius < 0.0f) return;
        const glm::dvec3 origin(center);
        const double range = radius;
        VisitCells(origin - range, origin + range, [&](const SpatialEntity& entity) {
            const auto delta = glm::dvec3(entity.Position) - origin;
            if (glm::dot(delta, delta) <= range * range) output.push_back(entity);
        });
        SortCandidates(output);
    }

    void SceneSpatialGrid::QueryFrustum(const SpatialBounds& enclosingBox, std::span<const glm::vec4> planes,
        std::vector<SpatialEntity>& output) const {
        output.clear();
        if (!IsValidBounds(enclosingBox)) return;
        for (const auto& plane : planes) {
            if (!IsFinite(glm::vec3(plane)) || !std::isfinite(plane.w)) return;
        }
        VisitCells(glm::dvec3(enclosingBox.Min) - m_MaximumExtent, glm::dvec3(enclosingBox.Max) + m_MaximumExtent,
            [&](const SpatialEntity& entity) {
            if (glm::any(glm::lessThan(entity.Bounds.Max, enclosingBox.Min)) ||
                glm::any(glm::greaterThan(entity.Bounds.Min, enclosingBox.Max))) return;
            for (const auto& plane : planes) {
                const glm::vec3 corner(plane.x >= 0 ? entity.Bounds.Max.x : entity.Bounds.Min.x,
                    plane.y >= 0 ? entity.Bounds.Max.y : entity.Bounds.Min.y,
                    plane.z >= 0 ? entity.Bounds.Max.z : entity.Bounds.Min.z);
                if (glm::dot(glm::dvec3(plane), glm::dvec3(corner)) + plane.w < 0.0) return;
            }
            output.push_back(entity);
        });
        SortCandidates(output);
    }
}
