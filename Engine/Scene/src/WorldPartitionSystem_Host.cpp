#include "WorldStreamInternal.hpp"
#include <Kite/CameraDirector.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Components.hpp>
#include <Kite/WorldRegionEdit.hpp>

namespace Kite {
bool WorldStream::IsOpen() const { return m->Running; }

WorldTicket WorldStream::SetSource(WorldSource source) {
    if (!m->Running || !source.Id || !(source.RadiusScale > 0) || !std::isfinite(source.RadiusScale) ||
        !std::isfinite(glm::length(source.Position)) || !std::isfinite(glm::length(source.Velocity))) return {};
    for (auto& [id, request] : m->Requests) {
        if (request.Source.Id == source.Id) {
            request.Source = source;
            return {m->Epoch, id};
        }
    }
    auto& request = m->Requests[++m->Serial];
    request.Source = source;
    request.State = DestinationState::Ready;
    return {m->Epoch, m->Serial};
}

WorldTicket WorldStream::RequestDestination(WorldCellKey key, uint32_t ticks) {
    if (!m->Running || !ticks || !m->Plan.Pin(key, ++m->Serial, WorldPartitionPlanner::PinKind::Destination)) return {};
    auto& request = m->Requests[m->Serial];
    request.Destination = key;
    request.Deadline = m->Tick + ticks;
    return {m->Epoch, m->Serial};
}

DestinationState WorldStream::Poll(WorldTicket ticket) const {
    auto it = m->Requests.find(ticket.Id);
    if (ticket.Epoch != m->Epoch || it == m->Requests.end()) return DestinationState::Cancelled;
    if (!it->second.Source.Id && it->second.State == DestinationState::Ready && !Ready(it->second.Destination))
        return DestinationState::Pending;
    return it->second.State;
}

void WorldStream::Release(WorldTicket ticket) {
    if (ticket.Epoch != m->Epoch) return;
    auto it = m->Requests.find(ticket.Id);
    if (it == m->Requests.end()) return;
    if (!it->second.Source.Id) m->Plan.Unpin(ticket.Id, WorldPartitionPlanner::PinKind::Destination);
    m->Requests.erase(it);
}

void WorldStream::FixedTick() {
    if (!m->Owner || !m->Running) return;
    auto& scene = *m->Owner;
    auto& director = scene.GetCameraDirector();
    auto camera = director.HasActiveCamera() ? scene.GetEntityByUUID(director.GetActiveCameraUUID()) : Entity{};
    if (!camera) camera = scene.GetPrimaryCameraEntity();
    const bool haveCamera = camera && camera.HasComponent<TransformComponent>();
    std::vector<WorldSource> sources;
    for (auto& [id, request] : m->Requests) if (request.Source.Id) sources.push_back(request.Source);
    auto view = scene.GetRegistry().view<IDComponent, TransformComponent, WorldStreamingSourceComponent>();
    for (auto entity : view) {
        const auto& source = view.get<WorldStreamingSourceComponent>(entity);
        if (!source.Enabled || !scene.IsEntityActiveInHierarchy(Entity{entity, &scene}) ||
            (source.FollowMainCamera && !haveCamera)) continue;
        auto& transform = source.FollowMainCamera ? camera.GetComponent<TransformComponent>() :
                                                   view.get<TransformComponent>(entity);
        sources.push_back({uint64_t(view.get<IDComponent>(entity).ID), transform.GetWorldTranslationD(), {},
                           source.RadiusScale, source.Priority});
    }
    if (sources.empty() && haveCamera)
        sources.push_back({uint64_t(camera.GetComponent<IDComponent>().ID),
                           camera.GetComponent<TransformComponent>().GetWorldTranslationD()});
    Pump(sources);
}

bool WorldRegionEdit::Begin(std::string_view full, std::set<uint64_t> visible, std::string& error) {
    WorldRecords doc;
    if (!doc.Parse(full, error)) return false;
    for (auto id : visible)
        if (!doc.Entities.contains(id)) { error = "Unknown region UUID"; return false; }
    for (auto& [id, record] : doc.Entities)
        if (record.Parent && visible.contains(id) != visible.contains(record.Parent)) {
            error = "Select the whole hierarchy";
            return false;
        }
    m_Full = std::move(doc);
    m_Visible = std::move(visible);
    m_Undo.clear();
    m_Redo.clear();
    return true;
}

std::string WorldRegionEdit::Region() const {
    WorldRecords subset;
    subset.Header = m_Full.Header;
    for (auto id : m_Visible) if (m_Full.Entities.contains(id)) subset.Entities[id] = m_Full.Entities.at(id);
    return subset.Write();
}

bool WorldRegionEdit::Apply(std::string_view edited, const std::set<uint64_t>& deleted, std::string& error) {
    WorldRecords delta;
    if (!delta.Parse(edited, error)) return false;
    auto next = m_Full;
    for (auto& [id, record] : delta.Entities) {
        if (!m_Visible.contains(id) || deleted.contains(id)) {
            error = "Invalid region edit";
            return false;
        }
        next.Entities[id] = record;
    }
    for (auto id : deleted) {
        if (!m_Visible.contains(id)) { error = "Unseen region deletion"; return false; }
        next.Entities.erase(id);
    }
    WorldRecords verified;
    if (!verified.Parse(next.Write(), error)) return false;
    if (verified.Entities.size() == m_Full.Entities.size() && verified.Write() == m_Full.Write()) return true;
    m_Redo.clear();
    m_Undo.push_back(std::move(m_Full));
    m_Full = std::move(verified);
    return true;
}

bool WorldRegionEdit::Redo() {
    if (m_Redo.empty()) return false;
    m_Undo.push_back(std::move(m_Full));
    m_Full = std::move(m_Redo.back());
    m_Redo.pop_back();
    return true;
}

bool WorldRegionEdit::Undo() {
    if (m_Undo.empty()) return false;
    m_Redo.push_back(std::move(m_Full));
    m_Full = std::move(m_Undo.back());
    m_Undo.pop_back();
    return true;
}
}
