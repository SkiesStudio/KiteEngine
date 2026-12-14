#pragma once
#include <Kite/WorldStream.hpp>
#include <Kite/JobSystem.hpp>
#include <chrono>
#include <unordered_set>

namespace Kite {
struct WorldStream::Impl {
    struct Completion {
        WorldCellKey Key;
        uint64_t Epoch, Revision, Generation;
        WorldFailure Failure{};
        std::string Reason;
        WorldRecords Records;
        std::shared_ptr<WorldProxyInput> Proxy;
    };
    struct Inbox {
        std::mutex Mutex;
        std::vector<Completion> Pending;
    };
    struct Group {
        std::vector<uint64_t> Ids;
        bool Persistent = false;
        std::vector<WorldRelease> Receipts;
        std::map<uint64_t, entt::entity> Handles;
    };
    struct Slot {
        WorldStatus Status;
        std::shared_ptr<std::atomic<bool>> Cancel;
        WorldRecords Records;
        std::shared_ptr<WorldProxyInput> Proxy;
        std::vector<Group> Groups;
        size_t Published = 0;
        bool Outgoing = false;
        uint32_t Retries = 0;
        uint64_t RetryTick = 0;
    };
    std::shared_ptr<Inbox> Results = std::make_shared<Inbox>();
    std::vector<JobHandle> Jobs;
    WorldPartitionPlanner Plan;
    WorldServices Services;
    std::map<WorldCellKey, Slot> Slots;
    struct Request {
        WorldCellKey Destination;
        WorldSource Source;
        uint64_t Deadline = 0;
        DestinationState State = DestinationState::Pending;
    };
    std::map<uint64_t, Request> Requests;
    struct Delta {
        WorldCellKey Cell;
        WorldRecord Record; // Empty text is a tombstone.
    };
    std::map<uint64_t, Delta> Journal;
    uint64_t SaveSerial = 0;
    bool Capture(WorldCellKey key, const Slot& slot, std::string& error);
    bool Overlay(WorldCellKey key, Slot& slot);
    Scene* Owner = nullptr;
    std::map<uint64_t, WorldCellKey> Owners;
    std::unordered_set<uint64_t> ProxyMembers;
    bool Prepare(WorldCellKey key, Slot& slot);
    bool Publish(WorldCellKey key, Slot& slot, Group& group, bool& outPhysicsChanged);
    void Remove(Group& group, bool& outPhysicsChanged);
    void Rollback(Slot& slot);
    void Mutate(std::chrono::steady_clock::time_point pumpStart);
    uint64_t LastGroupMutationMicros = 300ull;
    uint64_t Epoch = 0, Serial = 0, Stale = 0, Tick = 0;
    bool Running = false;
    void Start(WorldCellKey key);
    void Fail(WorldCellKey key, WorldFailure failure, std::string reason);
    void Collect();
};
}
