#include <Kite/SceneSpatialGrid.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace Kite {
    namespace {
        bool IsFiniteD(const glm::dvec3& value) {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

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

    glm::dvec3 SceneSpatialGrid::ComputeExtent(const SpatialEntity& entity) {
        const glm::dvec3 position = entity.EffectivePositionD();
        return glm::max(
            glm::abs(glm::dvec3(entity.Bounds.Min) - position),
            glm::abs(glm::dvec3(entity.Bounds.Max) - position));
    }

    void SceneSpatialGrid::RecomputeMaximumExtentIfDirty() const {
        if (!m_ExtentDirty) return;
        glm::dvec3 maxExtent(0.0);
        for (const auto& [cell, bucket] : m_Cells) {
            (void)cell;
            for (const auto& entry : bucket) {
                maxExtent = glm::max(maxExtent, ComputeExtent(entry));
            }
        }
        m_MaximumExtent = maxExtent;
        m_ExtentDirty = false;
    }

    glm::vec3 SceneSpatialGrid::GetMaximumExtent() const {
        RecomputeMaximumExtentIfDirty();
        return glm::vec3(m_MaximumExtent);
    }

    glm::ivec3 SceneSpatialGrid::FindCell(const glm::dvec3& position) const {
        const auto cell = glm::floor(position / static_cast<double>(m_CellSize));
        return glm::ivec3(glm::clamp(cell,
            glm::dvec3(std::numeric_limits<int>::min()), glm::dvec3(std::numeric_limits<int>::max())));
    }

    void SceneSpatialGrid::Upsert(const SpatialEntity& entity) {
        if (entity.Handle == entt::null) return;
        const glm::dvec3 posD = entity.EffectivePositionD();
        if (!IsFinite(entity.Position) || !IsFiniteD(posD) || !IsValidBounds(entity.Bounds)) {
            Remove(entity.Handle);
            return;
        }
        const auto cell = FindCell(posD);
        const auto existing = m_Locations.find(entity.Handle);
        glm::dvec3 oldExtent(0.0);
        bool hadOld = false;
        if (existing != m_Locations.end() && existing->second.Cell == cell) {
            auto& entry = m_Cells.at(cell)[existing->second.Index];
            if (entry.Position == entity.Position &&
                entry.UseDoublePosition == entity.UseDoublePosition &&
                (!entry.UseDoublePosition || entry.PositionD == entity.PositionD) &&
                entry.StableID == entity.StableID &&
                entry.Bounds.Min == entity.Bounds.Min && entry.Bounds.Max == entity.Bounds.Max) return;
            oldExtent = ComputeExtent(entry);
            hadOld = true;
            entry = entity;
        } else {
            if (existing != m_Locations.end()) {
                oldExtent = ComputeExtent(m_Cells.at(existing->second.Cell)[existing->second.Index]);
                hadOld = true;
            }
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
        const glm::dvec3 newExtent = ComputeExtent(entity);
        if (hadOld && !m_ExtentDirty &&
            ((oldExtent.x >= m_MaximumExtent.x && newExtent.x < m_MaximumExtent.x) ||
             (oldExtent.y >= m_MaximumExtent.y && newExtent.y < m_MaximumExtent.y) ||
             (oldExtent.z >= m_MaximumExtent.z && newExtent.z < m_MaximumExtent.z))) {
            m_ExtentDirty = true;
        }
        m_MaximumExtent = glm::max(m_MaximumExtent, newExtent);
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
        const auto& oldEntry = m_Cells.at(existing->second.Cell)[existing->second.Index];
        const glm::dvec3 oldExtent = ComputeExtent(oldEntry);
        if (!m_ExtentDirty &&
            (oldExtent.x >= m_MaximumExtent.x ||
             oldExtent.y >= m_MaximumExtent.y ||
             oldExtent.z >= m_MaximumExtent.z)) {
            m_ExtentDirty = true;
        }
        RemoveFromCell(existing->second);
        m_Locations.erase(existing);
        if (m_Locations.empty()) {
            m_MaximumExtent = glm::dvec3(0.0);
            m_ExtentDirty = false;
        }
        ++m_Revision;
    }

    void SceneSpatialGrid::Clear() {
        if (!m_Locations.empty()) ++m_Revision;
        m_Cells.clear();
        m_Locations.clear();
        m_MaximumExtent = glm::dvec3(0.0);
        m_ExtentDirty = false;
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
        QueryRadiusD(glm::dvec3(center), static_cast<double>(radius), output);
    }

    void SceneSpatialGrid::QueryRadiusD(const glm::dvec3& centerD, double radius,
        std::vector<SpatialEntity>& output) const {
        output.clear();
        if (!IsFiniteD(centerD) || !std::isfinite(radius) || radius < 0.0) return;
        VisitCells(centerD - radius, centerD + radius, [&](const SpatialEntity& entity) {
            const auto delta = entity.EffectivePositionD() - centerD;
            if (glm::dot(delta, delta) <= radius * radius) output.push_back(entity);
        });
        SortCandidates(output);
    }

    void SceneSpatialGrid::QuerySegmentRadius(const glm::vec3& start, const glm::vec3& end, float radius,
        std::vector<SpatialEntity>& output) const {
        output.clear();
        if (!IsFinite(start) || !IsFinite(end) || !std::isfinite(radius) || radius < 0.0f) return;
        const glm::dvec3 a(start);
        const glm::dvec3 b(end);
        const glm::dvec3 ab = b - a;
        const double abLenSq = glm::dot(ab, ab);
        const double range = radius;
        const double rangeSq = range * range;
        const glm::dvec3 boxMin = glm::min(a, b) - range;
        const glm::dvec3 boxMax = glm::max(a, b) + range;
        VisitCells(boxMin, boxMax, [&](const SpatialEntity& entity) {
            const glm::dvec3 p = entity.EffectivePositionD();
            const double t = (abLenSq > 0.0) ? std::clamp(glm::dot(p - a, ab) / abLenSq, 0.0, 1.0) : 0.0;
            const glm::dvec3 closest = a + t * ab;
            const glm::dvec3 delta = p - closest;
            if (glm::dot(delta, delta) <= rangeSq) output.push_back(entity);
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
        RecomputeMaximumExtentIfDirty();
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
