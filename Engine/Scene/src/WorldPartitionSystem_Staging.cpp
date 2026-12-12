#include "WorldStreamInternal.hpp"
#include <algorithm>
#include <stdexcept>

namespace Kite {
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
                done.Failure = result.Failure;
                done.Reason = std::move(result.Reason);
                if (done.Failure == WorldFailure::None && !cancel->load()) {
                    if (result.Text.size() > spec.ExpandedBytes) done.Failure = WorldFailure::Budget;
                    else if (!done.Records.Parse(result.Text, done.Reason) || done.Records.Entities.empty())
                        done.Failure = WorldFailure::Corrupt;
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
    }
}

void WorldStream::Pump(std::span<const WorldSource> sources) {
    if (!m->Running) return;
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
    if (m->Owner) m->Mutate();
    for (auto& [id, request] : m->Requests) {
        if (request.Source.Id || request.State != DestinationState::Pending) continue;
        const auto key = request.Destination;
        if (Ready(key)) request.State = DestinationState::Ready;
        else if (m->Tick >= request.Deadline || Status(key).State == WorldState::Failed) {
            request.State = DestinationState::Failed;
            m->Plan.Unpin(id);
        }
    }
}
}
