#include "WorldStreamInternal.hpp"
#include <Kite/WorldCellContainer.hpp>
#include <Kite/WorldManifest.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Package.hpp>
#include <Kite/StaticHLODContainer.hpp>
#include <algorithm>
#include <stdexcept>

namespace Kite {
WorldRead WorldStream::ReadPackage(const WorldCellSpec& spec, uint64_t world, uint64_t revision) {
    auto bytes = FileSystem::ReadBinaryFile(spec.Path);
    if (bytes.empty()) return {WorldFailure::IO, {}, spec.Path};
    LiveWorldCell cell;
    std::string error;
    if (bytes.size() != spec.Bytes || SHA256Hasher::Compute(bytes) != spec.Hash ||
        !WorldCellContainer::Decode(bytes, cell, error) || cell.World != world ||
        !revision || cell.Revision != spec.ContentRevision || cell.Payload.TileX != spec.Key.Tile.X ||
        cell.Payload.TileZ != spec.Key.Tile.Z || cell.Layer != spec.Key.Layer || cell.Roots != spec.Roots ||
        cell.Dependencies.size() != spec.Dependencies.size() ||
        cell.Source != SHA256Hasher::ComputeString(cell.Payload.SceneDeltaText))
        return {WorldFailure::Corrupt, {}, "Manifest mismatch " + spec.Path + " " + error};
    for (int axis = 0; axis < 3; ++axis)
        if (cell.Min[axis] != spec.Min[axis] || cell.Max[axis] != spec.Max[axis])
            return {WorldFailure::Corrupt, {}, "Bounds mismatch " + spec.Path};
    for (size_t i = 0; i < spec.Dependencies.size(); ++i)
        if (cell.Dependencies[i] != spec.Dependencies[i].Path)
            return {WorldFailure::Corrupt, {}, "Dependency mismatch " + spec.Path};
    WorldRead result{{}, std::move(cell.Payload.SceneDeltaText)};
    // Optional proxy data is read on the same worker. Missing or stale coverage
    // must leave the verified simulation payload and its detail route usable.
    if (!cell.HLODAssetPath.empty()) {
        auto input = std::make_shared<WorldProxyInput>();
        input->Key = spec.Key;
        auto read = [&](const std::string& path, std::vector<uint8_t>& dst) {
            auto entry = std::find_if(spec.Dependencies.begin(), spec.Dependencies.end(),
                [&](const auto& d) { return !d.Required && d.Path == path; });
            if (entry == spec.Dependencies.end() || !entry->Bytes || entry->Bytes > (2u << 20)) return false;
            auto* package = FileSystem::GetMountedPackage();
            auto* meta = package ? package->GetEntry(path) : nullptr;
            if (!meta || meta->Compression || meta->Size != entry->Bytes) return false;
            dst = FileSystem::ReadBinaryFile(path);
            return dst.size() == entry->Bytes;
        };
        StaticHLOD p;
        if (!read(cell.HLODAssetPath,input->Mesh) || !StaticHLODContainer::Decode(input->Mesh,p,error) ||
            p.Path() != cell.HLODAssetPath || p.World != world || p.Layer != spec.Key.Layer ||
            p.X != spec.Key.Tile.X || p.Z != spec.Key.Tile.Z) return result;
        for (size_t i = 0; i < p.Pages.size(); ++i)
            if (!read(p.PagePath(i),input->Pages[i]) || SHA256Hasher::Compute(input->Pages[i]) != p.Pages[i]) return result;
        result.Proxy = std::move(input);
    }
    return result;
}

bool WorldStream::Mount(Scene& scene, std::string& error, WorldServices services) {
    const auto* doc = WorldPartitionDocument::Get(scene);
    if (!doc || !doc->Streaming.Enabled) return true;
    auto* package = FileSystem::GetMountedPackage();
    const auto path = WorldManifestCodec::Path(doc->WorldUUID);
    if (!package || !package->HasEntry(path)) {
        error = "Missing " + path + ". Recook the partitioned world.";
        return false;
    }
    WorldManifest manifest;
    if (!WorldManifestCodec::Decode(FileSystem::ReadTextFile(path), *doc, manifest, error)) return false;
    for (auto& c : manifest.Cells) {
        auto* entry = package->GetEntry(c.Path);
        if (!entry || entry->Compression || entry->Size != c.Bytes) {
            error = "Missing or non-store-only cell " + c.Path;
            return false;
        }
        for (auto id : c.Roots) if (scene.GetEntityByUUID(UUID(id))) {
            error = "Duplicate root in " + c.Path;
            return false;
        }
        for (auto& dep : c.Dependencies) if (dep.Required && !package->HasEntry(dep.Path)) {
            error = "Missing world dependency " + dep.Path;
            return false;
        }
    }
    if (!services.Read) services.Read = ReadPackage;
    if (Attach(scene).Open(std::move(manifest), std::move(services))) return true;
    error = "World admission failed for " + path;
    return false;
}

WorldStream::WorldStream() : m(std::make_unique<Impl>()) {}
WorldStream::~WorldStream() { Stop(); }
WorldPartitionPlanner& WorldStream::Planner() { return m->Plan; }
uint64_t WorldStream::StaleResults() const { return m->Stale; }

WorldStatus WorldStream::Status(WorldCellKey key) const {
    auto it = m->Slots.find(key);
    return it == m->Slots.end() ? WorldStatus{} : it->second.Status;
}

bool WorldStream::Open(WorldManifest manifest, WorldServices services, WorldLimits limits) {
    WorldPartitionPlanner next;
    if (!services.Read || (!services.Dispatch && !JobSystem::IsInitialized()) ||
        !next.Open(std::move(manifest), limits)) return false;
    Stop();
    m->Plan = std::move(next);
    m->Services = std::move(services);
    m->Running = true;
    return true;
}

void WorldStream::Stop() {
    m->Running = false;
    ++m->Epoch;
    for (auto& [key, slot] : m->Slots) if (slot.Cancel) slot.Cancel->store(true);
    for (auto& job : m->Jobs) job.Wait();
    m->Jobs.clear();
    m->Results = std::make_shared<Impl::Inbox>();
    for (auto& [key, slot] : m->Slots) m->Rollback(slot);
    m->Slots.clear();
    m->ProxyMembers.clear();
    m->Services = {};
    m->Requests.clear();
    m->Journal.clear();
    m->SaveSerial = 0;
    m->Plan = {};
}

void WorldStream::Impl::Start(WorldCellKey key) {
    auto& slot = Slots[key];
    auto cancel = slot.Cancel = std::make_shared<std::atomic<bool>>(false);
    slot.Status = {WorldState::Reading, {}, ++Serial};
    slot.RetryTick = 0;
    const auto& world = Plan.Manifest();
    // No registry, session pointer or borrowed manifest memory crosses this boundary.
    auto work = [inbox = std::weak_ptr<Inbox>(Results), cancel, read = Services.Read,
                 spec = *Plan.Find(key), worldId = world.Document.WorldUUID, revision = world.Revision,
                 epoch = Epoch, generation = Serial] {
        Completion done{spec.Key, epoch, revision, generation};
        try {
            if (!cancel->load()) {
                auto result = read(spec, worldId, revision);
                done.Proxy = std::move(result.Proxy);
                done.Failure = result.Failure;
                done.Reason = std::move(result.Reason);
                if (done.Failure == WorldFailure::None && !cancel->load()) {
                    if (result.Text.size() > spec.ExpandedBytes) done.Failure = WorldFailure::Budget;
                    else if (!done.Records.Parse(result.Text, done.Reason) || done.Records.Entities.empty())
                        done.Failure = WorldFailure::Corrupt;
                    else if (done.Proxy) {
                        // Only members of this exact product need per-frame mutation checks.
                        StaticHLOD p;
                        std::string error;
                        if (!StaticHLODContainer::Decode(done.Proxy->Mesh,p,error) || p.World!=worldId ||
                            p.X!=spec.Key.Tile.X || p.Z!=spec.Key.Tile.Z || p.Layer!=spec.Key.Layer ||
                            std::any_of(p.Members.begin(),p.Members.end(),[&](auto& m) {
                                return m.Submesh || !done.Records.Entities.contains(m.Entity);
                            })) done.Proxy.reset();
                        else {
                            done.Proxy->Authored.clear();
                            for (auto& m : p.Members) done.Proxy->Authored.try_emplace(m.Entity);
                        }
                    }
                }
            }
        } catch (const std::exception& e) {
            done.Failure = WorldFailure::IO;
            done.Reason = e.what();
        }
        if (auto queue = inbox.lock()) {
            std::lock_guard lock(queue->Mutex);
            queue->Pending.push_back(std::move(done));
        }
    };
    if (Services.Dispatch) Services.Dispatch(std::move(work));
    else if (JobSystem::IsInitialized()) {
        auto job = JobSystem::Dispatch(std::move(work));
        if (job.IsValid()) Jobs.emplace_back(std::move(job));
        else Fail(key, WorldFailure::IO, "Dispatch failed");
    } else Fail(key, WorldFailure::IO, "Job system unavailable");
}

void WorldStream::Impl::Fail(WorldCellKey key, WorldFailure failure, std::string reason) {
    auto& slot = Slots.at(key);
    Rollback(slot);
    slot.Records = {};
    slot.Status.State = WorldState::Failed;
    slot.Status.Failure = failure;
    slot.Status.Reason = std::move(reason);
    Plan.Quarantine(key);
    Plan.Release(key);
}

void WorldStream::Impl::Collect() {
    std::erase_if(Jobs, [](auto& job) { return job.IsComplete(); });
    std::vector<Completion> done;
    {
        std::lock_guard lock(Results->Mutex);
        done.swap(Results->Pending);
    }
    std::sort(done.begin(), done.end(), [](auto& a, auto& b) { return a.Generation < b.Generation; });
    for (auto& c : done) {
        auto it = Slots.find(c.Key);
        if (it == Slots.end() || c.Epoch != Epoch || c.Revision != Plan.Manifest().Revision ||
            it->second.Status.Generation != c.Generation || it->second.Status.State != WorldState::Reading ||
            it->second.RetryTick) {
            ++Stale;
            continue;
        }
        auto& slot = it->second;
        if (slot.Outgoing) {
            ++Stale;
            Plan.Release(c.Key);
            Slots.erase(it);
            continue;
        }
        if (c.Failure == WorldFailure::IO && slot.Retries < 2) {
            slot.RetryTick = Tick + (1u << ++slot.Retries);
            continue;
        }
        if (c.Failure != WorldFailure::None) {
            Fail(c.Key, c.Failure, std::move(c.Reason));
            continue;
        }
        Plan.ReadFinished(c.Key);
        slot.Status.State = WorldState::Staged;
        slot.Status.Count = c.Records.Entities.size();
        slot.Records = std::move(c.Records);
        slot.Proxy = std::move(c.Proxy);
        if (slot.Proxy) slot.Proxy->Generation = c.Generation;
    }
}

void WorldStream::Pump(std::span<const WorldSource> sources) {
    if (!m->Running) return;
    const auto pumpStart = std::chrono::steady_clock::now();
    ++m->Tick;
    auto demand = m->Plan.Plan(sources);
    for (auto key : demand.Retire) {
        auto& slot = m->Slots.at(key);
        if (slot.Status.State == WorldState::Reading && !slot.RetryTick) {
            slot.Outgoing = true;
            slot.Cancel->store(true);
        } else if (slot.Published) {
            if (slot.Status.State != WorldState::Retiring &&
                !m->Capture(key, slot, slot.Status.Reason)) {
                slot.Status.Failure = WorldFailure::Save;
                continue;
            }
            slot.Status.State = WorldState::Retiring;
        } else {
            m->Rollback(slot);
            m->Plan.Release(key);
            m->Slots.erase(key);
        }
    }
    m->Collect();
    for (auto& [key, slot] : m->Slots)
        if (slot.RetryTick && slot.RetryTick <= m->Tick) m->Start(key);
    for (auto key : demand.Read) m->Start(key);
    if (m->Owner) m->Mutate(pumpStart);
    for (auto& [id, request] : m->Requests) {
        if (request.Source.Id || request.State != DestinationState::Pending) continue;
        const auto key = request.Destination;
        if (Ready(key)) request.State = DestinationState::Ready;
        else if (m->Tick >= request.Deadline || Status(key).State == WorldState::Failed) {
            request.State = DestinationState::Failed;
            m->Plan.Unpin(id, WorldPartitionPlanner::PinKind::Destination);
        }
    }
}
}
