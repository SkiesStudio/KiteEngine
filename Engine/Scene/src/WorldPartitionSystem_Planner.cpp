#include <Kite/WorldPartitionSystem.hpp>
#include <algorithm>
#include <cmath>
#include <tuple>
#include <limits>

namespace Kite {
namespace {
    bool Finite(glm::dvec3 v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    int32_t Tile(double metres, double size) {
        return int32_t(std::clamp(std::floor(metres / size), double(INT32_MIN), double(INT32_MAX)));
    }

    struct Interest {
        bool Pinned = false, Safety = false, In = false, Keep = false, Predicted = false;
        int64_t Priority = INT64_MIN;
        double Distance = std::numeric_limits<double>::max(), ETA = std::numeric_limits<double>::max();
        uint64_t Age = 0;
    };
}

bool WorldPartitionPlanner::Open(WorldManifest manifest, WorldLimits limits) {
    if (!manifest.Document.Validate() || !manifest.Document.Streaming.Enabled || !manifest.Revision ||
        !limits.WorkerBytes || !limits.Spawn || !limits.Teardown || !limits.MutationMicros ||
        !std::isfinite(limits.LeadSeconds) || limits.LeadSeconds < 0 ||
        !std::isfinite(limits.MaxLead) || limits.MaxLead < 0 || !m_Active.empty()) return false;
    WorldPartitionPlanner next;
    next.m_Limits = limits;
    auto& doc = manifest.Document;
    const double size = doc.Streaming.CellSizeMeters;
    for (uint8_t i = 0; i < doc.BuiltinNames.size(); ++i)
        next.m_Layers.emplace(i, WorldPartitionLayerDefinition{i, std::string(doc.BuiltinNames[i])});
    for (auto& layer : doc.Layers) next.m_Layers.emplace(layer.Id, layer);
    std::map<std::string, uint64_t> assets;
    for (size_t i = 0; i < manifest.Cells.size(); ++i) {
        const auto& cell = manifest.Cells[i];
        if (!doc.HasLayer(cell.Key.Layer) || cell.Key.Layer == 1 || !cell.Bytes || !cell.ExpandedBytes ||
            !Finite(cell.Min) || !Finite(cell.Max) || glm::any(glm::greaterThan(cell.Min, cell.Max)) ||
            !next.m_Index.emplace(cell.Key, i).second) return false;
        std::set<std::string> seen;
        for (const auto& dep : cell.Dependencies) {
            if (dep.Path.empty() || !seen.insert(dep.Path).second ||
                assets.emplace(dep.Path, dep.Bytes).first->second != dep.Bytes) return false;
        }
        const int64_t x0 = Tile(cell.Min.x, size), x1 = Tile(cell.Max.x, size);
        const int64_t z0 = Tile(cell.Min.z, size), z1 = Tile(cell.Max.z, size);
        if (x1 - x0 >= 4096 || z1 - z0 >= 4096 || (x1 - x0 + 1) * (z1 - z0 + 1) > 4096)
            return false; // Larger footprints belong in the root.
        for (auto x = x0; x <= x1; ++x)
            for (auto z = z0; z <= z1; ++z) next.m_Tiles[int32_t(x)][int32_t(z)].push_back(i);
    }
    next.m_World = std::move(manifest);
    *this = std::move(next);
    return true;
}

const WorldCellSpec* WorldPartitionPlanner::Find(WorldCellKey key) const {
    const auto it = m_Index.find(key);
    return it == m_Index.end() ? nullptr : &m_World.Cells[it->second];
}

bool WorldPartitionPlanner::Pin(WorldCellKey key, uint64_t token) {
    return Pin(key, token, PinKind::External);
}

bool WorldPartitionPlanner::Pin(WorldCellKey key, uint64_t token, PinKind kind) {
    if (!token || !Find(key) || !m_Layers.at(key.Layer).Enabled) return false;
    m_Pins[key].emplace(kind, token);
    return true;
}

void WorldPartitionPlanner::Unpin(uint64_t token) {
    Unpin(token, PinKind::External);
}

void WorldPartitionPlanner::Unpin(uint64_t token, PinKind kind) {
    std::erase_if(m_Pins, [kind, token](auto& pair) {
        pair.second.erase({kind, token});
        return pair.second.empty();
    });
}

bool WorldPartitionPlanner::SetLayers(const std::map<uint8_t, bool>& changes) {
    for (auto [id, enabled] : changes)
        if (!m_Layers.contains(id) || (!enabled && (id == 1 ||
            std::any_of(m_Pins.begin(), m_Pins.end(), [id](auto& p) { return p.first.Layer == id; }))))
            return false;
    for (auto [id, enabled] : changes) m_Layers.at(id).Enabled = enabled;
    return true;
}

void WorldPartitionPlanner::ReadFinished(WorldCellKey key) {
    auto it = m_Active.find(key);
    if (it == m_Active.end() || !it->second.Reading) return;
    it->second.Reading = false;
    m_Reading -= Find(key)->Bytes;
    --m_Jobs;
}

bool WorldPartitionPlanner::Reconcile(WorldCellKey key, uint64_t bytes) {
    auto it = m_Active.find(key);
    if (!bytes || it == m_Active.end()) return false;
    const auto other = m_Bytes - it->second.Size;
    if (bytes > m_World.Document.Streaming.RamBudgetBytes - other) return false;
    it->second.Size = bytes;
    m_Bytes = other + bytes;
    m_Peak = std::max(m_Peak, m_Bytes);
    return true;
}

void WorldPartitionPlanner::Release(WorldCellKey key) {
    auto it = m_Active.find(key);
    if (it == m_Active.end()) return;
    ReadFinished(key);
    m_Bytes -= it->second.Size;
    for (auto& dep : Find(key)->Dependencies) {
        auto ref = m_References.find(dep.Path);
        if (!--ref->second) {
            m_Bytes -= dep.Bytes;
            m_References.erase(ref);
        }
    }
    m_Active.erase(it);
}

WorldDemand WorldPartitionPlanner::Plan(std::span<const WorldSource> sources) {
    WorldDemand result;
    ++m_Tick;
    const auto& config = m_World.Document.Streaming;
    const double size = config.CellSizeMeters;
    const uint64_t cap = config.RamBudgetBytes;
    const uint64_t high = cap - cap / 10, low = cap - cap / 4;
    std::map<WorldCellKey, Interest> nearby;
    for (auto& [key, owners] : m_Pins) nearby[key].Pinned = true;
    double maxScale = 1;
    for (auto& [id, l] : m_Layers) if (l.Enabled) maxScale = std::max(maxScale, l.RadiusScale);
    bool camera = false;
    for (auto& src : sources) {
        if (!src.Id || !Finite(src.Position) || !Finite(src.Velocity) || src.RadiusScale <= 0) continue;
        const double radius = config.StreamOutRadiusMeters * maxScale * src.RadiusScale + m_Limits.MaxLead;
        const double speed = glm::length(src.Velocity);
        if (!std::isfinite(radius) || !std::isfinite(speed)) continue;
        camera = true;
        const auto& p = src.Position;
        const auto lead = speed > 0 ? src.Velocity * std::min(m_Limits.LeadSeconds, m_Limits.MaxLead / speed) : glm::dvec3(0);
        const auto lastX = Tile(p.x + radius, size), lastZ = Tile(p.z + radius, size);
        std::set<size_t> visited;
        for (auto x = m_Tiles.lower_bound(Tile(p.x - radius, size)); x != m_Tiles.end() && x->first <= lastX; ++x) {
            auto& column = x->second;
            for (auto z = column.lower_bound(Tile(p.z - radius, size)); z != column.end() && z->first <= lastZ; ++z)
                visited.insert(z->second.begin(), z->second.end());
        }
        result.Visited += visited.size();
        for (auto index : visited) {
            const auto& c = m_World.Cells[index];
            const auto& layer = m_Layers.at(c.Key.Layer);
            if (!layer.Enabled) continue;
            auto distance = [&](glm::dvec3 point) { return glm::length(point - glm::clamp(point, c.Min, c.Max)); };
            const auto d = distance(p), scale = layer.RadiusScale * src.RadiusScale;
            const double enter = config.StreamInRadiusMeters * scale;
            const bool in = d <= enter, predicted = distance(p + lead) <= enter;
            auto& v = nearby[c.Key];
            v.Distance = std::min(v.Distance, d);
            v.Keep |= d <= config.StreamOutRadiusMeters * scale;
            if (!in && !predicted) continue;
            v.Safety |= src.Safety && d <= std::min(enter, size * 0.25);
            v.In |= in;
            v.Predicted |= predicted;
            v.Priority = std::max(v.Priority, int64_t(src.Priority) + layer.Priority);
            if (in) v.ETA = 0;
            else if (speed) v.ETA = std::min(v.ETA, (d - enter) / speed);
        }
    }

    std::vector<WorldCellKey> candidates, optional;
    std::map<WorldCellKey, uint64_t> wait;
    for (auto& [k, i] : nearby) {
        if (m_Failed.contains(k) || m_Active.contains(k) || !(i.Pinned || i.In || i.Predicted)) continue;
        auto first = wait[k] = m_Wait.contains(k) ? m_Wait.at(k) : m_Tick;
        i.Age = m_Tick - first;
        result.OldestWait = std::max(result.OldestWait, i.Age);
        candidates.push_back(k);
    }
    m_Wait.swap(wait);
    for (auto& [k, a] : m_Active) {
        const auto& i = nearby[k];
        if (i.Pinned || i.In) a.LastUse = m_Tick;
        else if (!m_Layers.at(k.Layer).Enabled || (camera && !i.Keep && !i.Predicted))
            result.Retire.push_back(k);
        else if (camera) optional.push_back(k);
    }
    if (m_Bytes >= high) {
        std::sort(optional.begin(), optional.end(), [&](auto a, auto b) {
            auto rank = [&](auto k) { return std::tuple(m_Active.at(k).LastUse, -nearby.at(k).Distance, k); };
            return rank(a) < rank(b);
        });
        uint64_t target = m_Bytes;
        for (auto key : optional) {
            if (target <= low) break;
            result.Retire.push_back(key);
            target -= m_Active.at(key).Size;
        }
    }
    auto rank = [&](auto k) {
        const auto& v = nearby.at(k);
        return std::tuple(!v.Pinned, !v.Safety, !v.In, v.Age < 120, ~v.Priority, v.ETA,
                          UINT64_MAX - v.Age, v.Distance, k);
    };
    std::sort(candidates.begin(), candidates.end(), [&](auto a, auto b) { return rank(a) < rank(b); });
    for (auto key : candidates) {
        const auto& spec = *Find(key);
        const auto& interest = nearby.at(key);
        if (m_Jobs >= config.MaxConcurrentLoads || spec.Bytes > m_Limits.WorkerBytes - m_Reading) {
            ++result.Blocked;
            continue;
        }
        const auto budget = interest.In || interest.Pinned ? cap : high - 1;
        uint64_t cost = spec.ExpandedBytes;
        bool fits = m_Bytes <= budget && cost <= budget - m_Bytes;
        for (auto& dep : spec.Dependencies) if (!m_References.contains(dep.Path)) {
            if (!fits || dep.Bytes > budget - m_Bytes - cost) { fits = false; break; }
            cost += dep.Bytes;
        }
        if (!fits) { ++result.Blocked; continue; }
        for (auto& dep : spec.Dependencies) ++m_References[dep.Path];
        m_Active.emplace(key, Reservation{spec.ExpandedBytes, m_Tick, true});
        m_Bytes += cost;
        m_Peak = std::max(m_Peak, m_Bytes);
        m_Reading += spec.Bytes;
        ++m_Jobs;
        m_Wait.erase(key);
        result.Read.push_back(key);
    }
    return result;
}
}
