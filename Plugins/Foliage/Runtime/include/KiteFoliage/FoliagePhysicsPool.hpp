#pragma once
#include <Kite/PluginSDK.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace KiteFoliage {

struct NativeFoliageVolume;

struct FoliageColliderSlotKey {
    std::int32_t CellX = 0;
    std::int32_t CellZ = 0;
    std::string SpeciesId;
    std::uint32_t InstanceIndex = 0u;

    bool operator==(const FoliageColliderSlotKey&) const = default;
};

struct FoliageColliderPoolEntry {
    FoliageColliderSlotKey Key{};
    std::uint64_t BodyId = 0ull;
};

struct FoliagePhysicsPoolStats {
    std::uint32_t ActiveColliderCount = 0u;
    std::uint32_t EligibleTrunkCount = 0u;
    std::uint32_t PoolCapacity = 0u;
    bool PoolSaturated = false;
};

class FoliagePhysicsPool {
public:
    FoliagePhysicsPoolStats Stats{};
    std::vector<FoliageColliderPoolEntry> ActiveEntries;

    void Update(const NativeFoliageVolume& volume,
                const Kite::SDK::PhysicsService* physics,
                std::uint64_t owner,
                float observerX,
                float observerY,
                float observerZ);

    bool ReleaseInstanceCollider(std::int32_t cellX,
                                 std::int32_t cellZ,
                                 const std::string& speciesId,
                                 std::uint32_t instanceIndex,
                                 const Kite::SDK::PhysicsService* physics,
                                 std::uint64_t owner,
                                 std::uint64_t sceneId);

    void ClearAll(const Kite::SDK::PhysicsService* physics,
                  std::uint64_t owner,
                  std::uint64_t sceneId);

    static void EmitNavMeshTrunkObstacles(const NativeFoliageVolume& volume,
                                          const float* clipMin3,
                                          const float* clipMax3,
                                          Kite::SDK::NavWalkableEmitFn emit,
                                          void* emitUser);
};

} // namespace KiteFoliage
