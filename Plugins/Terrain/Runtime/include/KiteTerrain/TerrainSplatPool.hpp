#pragma once
#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace KiteTerrain {

struct TerrainSplatPool {
    static constexpr std::uint32_t kMaxSlices = 2048u;

    struct Slot {
        std::uint32_t ChunkIndex = UINT32_MAX;
        std::uint64_t LastUsedTick = 0ull;
        bool Occupied = false;
    };

    std::uint32_t Capacity = 0u;
    std::uint32_t SplatRes = 0u;
    std::uint64_t Tick = 0ull;
    std::vector<Slot> Slots;
    std::vector<std::uint32_t> FreeSlices;
    std::unordered_map<std::uint32_t, std::uint32_t> ChunkToSlice;

    void Configure(std::uint32_t desiredSlices, std::uint32_t splatRes) {
        Capacity = std::clamp(desiredSlices, 1u, kMaxSlices);
        SplatRes = splatRes;
        Tick = 0ull;
        Slots.assign(Capacity, Slot{});
        FreeSlices.clear();
        FreeSlices.reserve(Capacity);
        for (std::uint32_t i = Capacity; i > 0u; --i) {
            FreeSlices.push_back(i - 1u);
        }
        ChunkToSlice.clear();
        ChunkToSlice.reserve(Capacity);
    }

    void Reset() noexcept {
        Capacity = 0u;
        SplatRes = 0u;
        Tick = 0ull;
        Slots.clear();
        FreeSlices.clear();
        ChunkToSlice.clear();
    }

    std::uint32_t AcquireSlice(std::uint32_t chunkIndex, std::uint32_t* outEvictedChunk = nullptr) {
        if (outEvictedChunk) *outEvictedChunk = UINT32_MAX;
        if (Capacity == 0u) {
            Configure(1u, std::max(1u, SplatRes));
        }
        ++Tick;
        if (const auto it = ChunkToSlice.find(chunkIndex); it != ChunkToSlice.end()) {
            const std::uint32_t slice = it->second;
            if (slice < Slots.size()) {
                Slots[slice].LastUsedTick = Tick;
                Slots[slice].Occupied = true;
            }
            return slice;
        }

        std::uint32_t slice = 0u;
        if (!FreeSlices.empty()) {
            slice = FreeSlices.back();
            FreeSlices.pop_back();
        } else {
            std::uint64_t oldestTick = UINT64_MAX;
            for (std::uint32_t i = 0u; i < Capacity; ++i) {
                if (!Slots[i].Occupied) {
                    slice = i;
                    break;
                }
                if (Slots[i].LastUsedTick < oldestTick) {
                    oldestTick = Slots[i].LastUsedTick;
                    slice = i;
                }
            }
            if (Slots[slice].Occupied && Slots[slice].ChunkIndex != UINT32_MAX) {
                if (outEvictedChunk) *outEvictedChunk = Slots[slice].ChunkIndex;
                ChunkToSlice.erase(Slots[slice].ChunkIndex);
            }
        }

        Slots[slice].ChunkIndex = chunkIndex;
        Slots[slice].LastUsedTick = Tick;
        Slots[slice].Occupied = true;
        ChunkToSlice[chunkIndex] = slice;
        return slice;
    }

    bool ReleaseSlice(std::uint32_t chunkIndex) {
        const auto it = ChunkToSlice.find(chunkIndex);
        if (it == ChunkToSlice.end()) return false;
        const std::uint32_t slice = it->second;
        ChunkToSlice.erase(it);
        if (slice < Slots.size()) {
            Slots[slice] = Slot{};
            FreeSlices.push_back(slice);
        }
        return true;
    }

    std::uint32_t FindSlice(std::uint32_t chunkIndex) const noexcept {
        const auto it = ChunkToSlice.find(chunkIndex);
        return (it != ChunkToSlice.end()) ? it->second : UINT32_MAX;
    }

    std::uint32_t ResidentSliceCount() const noexcept {
        return static_cast<std::uint32_t>(ChunkToSlice.size());
    }
};

} // namespace KiteTerrain
