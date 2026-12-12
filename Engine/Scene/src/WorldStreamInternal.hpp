#pragma once
#include <Kite/WorldStream.hpp>
#include <Kite/JobSystem.hpp>

namespace Kite {
struct WorldStream::Impl {
    struct Completion {
        WorldCellKey Key;
        uint64_t Epoch, Revision, Generation;
        WorldFailure Failure{};
        std::string Reason;
        WorldRecords Records;
    };
    struct Inbox {
        std::mutex Mutex;
        std::vector<Completion> Pending;
    };
    struct Slot {
        WorldStatus Status;
        std::shared_ptr<std::atomic<bool>> Cancel;
        WorldRecords Records;
        bool Outgoing = false;
        uint32_t Retries = 0;
        uint64_t RetryTick = 0;
    };
    std::shared_ptr<Inbox> Results = std::make_shared<Inbox>();
    std::vector<JobHandle> Jobs;
    WorldPartitionPlanner Plan;
    WorldServices Services;
    std::map<WorldCellKey, Slot> Slots;
    uint64_t Epoch = 0, Serial = 0, Stale = 0, Tick = 0;
    bool Running = false;
    void Start(WorldCellKey key);
    void Fail(WorldCellKey key, WorldFailure failure, std::string reason);
    void Collect();
};
}
