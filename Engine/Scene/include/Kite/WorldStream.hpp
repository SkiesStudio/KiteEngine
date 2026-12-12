#pragma once
#include <Kite/WorldPartitionSystem.hpp>
#include <Kite/WorldRecords.hpp>

namespace Kite {
    enum class DestinationState { Pending, Ready, Failed, Cancelled };
    struct WorldTicket {
        uint64_t Epoch = 0, Id = 0;
        explicit operator bool() const { return Id != 0; }
    };
    enum class WorldState { Absent, Reading, Staged, Activating, Resident, Retiring, Failed };
    enum class WorldFailure { None, IO, Corrupt, Budget, Duplicate, Registration, Save, Timeout };
    struct WorldStatus {
        WorldState State{};
        WorldFailure Failure{};
        uint64_t Generation = 0;
        size_t Prepared = 0, Count = 0;
        std::string Reason;
    };
    struct WorldProxyRuntime { virtual ~WorldProxyRuntime() = default; };
    struct WorldProxyInput {
        mutable std::shared_ptr<WorldProxyRuntime> Runtime;
        std::map<uint64_t,SHA256Digest> Authored;
        std::vector<uint8_t> Mesh;
        std::array<std::vector<uint8_t>,3> Pages;
        WorldCellKey Key;
        uint64_t Generation = 0;
    };
    struct WorldRead {
        WorldFailure Failure{};
        std::string Text, Reason;
        std::shared_ptr<WorldProxyInput> Proxy;
    };
    using WorldRelease = std::function<void()>;
    struct WorldServices {
        using Job = std::function<void()>;
        // Dispatchers own the job until it completes, including after cancellation.
        std::function<void(Job)> Dispatch;
        std::function<WorldRead(const WorldCellSpec&, uint64_t, uint64_t)> Read;
        // Called on private records. Failure unwinds successful preparations in reverse order.
        std::function<bool(WorldCellKey, uint64_t, Entity, WorldRelease&)> Prepare;
        std::function<bool(WorldCellKey, uint64_t)> RenderReady;
    };

    class WorldStream {
    public:
        KITE_API WorldStream();
        KITE_API ~WorldStream();
        WorldStream(const WorldStream&) = delete;
        WorldStream& operator=(const WorldStream&) = delete;
        KITE_API bool Open(WorldManifest manifest, WorldServices services, WorldLimits limits = {});
        KITE_API void Stop();
        KITE_API static WorldStream& Attach(Scene& scene);
        KITE_API static bool Mount(Scene& scene, std::string& error, WorldServices services = {});
        KITE_API static WorldRead ReadPackage(const WorldCellSpec& spec, uint64_t world, uint64_t revision);
        KITE_API static WorldStream* Get(Scene& scene);
        KITE_API static void Detach(Scene& scene);
        KITE_API std::shared_ptr<const WorldProxyInput> ProxyFor(uint64_t id) const;
        KITE_API Entity Resolve(uint64_t world, uint64_t entity) const;
        KITE_API bool Ready(WorldCellKey key, bool requireRender = true) const;
        KITE_API void Pump(std::span<const WorldSource> sources);
        KITE_API void FixedTick();
        KITE_API WorldTicket SetSource(WorldSource source);
        KITE_API WorldTicket RequestDestination(WorldCellKey key, uint32_t timeoutTicks);
        KITE_API DestinationState Poll(WorldTicket ticket) const;
        KITE_API void Release(WorldTicket ticket);
        KITE_API bool IsOpen() const;
        KITE_API bool Transfer(uint64_t entity, WorldCellKey destination);
        KITE_API bool Save(const std::filesystem::path& file, std::string& error,
                           const std::function<bool()>& cancelled = {});
        KITE_API bool Restore(const std::filesystem::path& file, std::string& error);
        KITE_API uint64_t SaveGeneration() const;
        KITE_API WorldStatus Status(WorldCellKey key) const;
        KITE_API WorldPartitionPlanner& Planner();
        KITE_API uint64_t StaleResults() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m;
    };
}
