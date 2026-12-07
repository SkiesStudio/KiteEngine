#pragma once

#include <Kite/Export.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace Kite::RHI {

    /// Byte-locked 32-byte GPU CSR morph delta entry (matches Kite::SkeletalMorphCSRDelta and HLSL KiteMorphCSRDelta).
    struct alignas(16) RHIMorphCSRDelta {
        glm::vec3 DeltaPos{ 0.0f };
        uint32_t  TargetIndexAndFlags = 0u;
        uint32_t  DeltaNormalXY = 0u;
        uint32_t  DeltaNormalZTangentX = 0u;
        uint32_t  DeltaTangentYZ = 0u;
        uint32_t  Reserved = 0u;
    };
    static_assert(sizeof(RHIMorphCSRDelta) == 32u, "RHIMorphCSRDelta must be 32 bytes");

    /// Byte-locked 16-byte GPU per-active-target weight entry (matches HLSL KiteMorphActiveWeight).
    struct alignas(16) RHIMorphActiveWeight {
        uint32_t TargetIndex = 0u;
        float    CurrWeight = 0.0f;
        float    PrevWeight = 0.0f;
        uint32_t Reserved = 0u;
    };
    static_assert(sizeof(RHIMorphActiveWeight) == 16u, "RHIMorphActiveWeight must be 16 bytes");

    struct RHIMorphDeltaAllocation {
        uint32_t BaseDeltaOffset = 0u;
        uint32_t DeltaCount = 0u;
        bool Valid = false;
    };

    struct RHIMorphDeltaArenaStats {
        uint32_t CachedMeshCount = 0u;
        uint32_t UsedDeltaCount = 0u;
        uint32_t CapacityDeltaCount = 0u;
        uint64_t CapacityBytes = 0ull;
        uint64_t GrowthCount = 0ull;
        bool Initialized = false;
    };

    /// Pooled GPU arena storing retained vertex-indexed CSR morph deltas across all active skeletal meshes.
    /// Index 0 is permanently reserved as a zeroed sentinel so GetArenaSRV() is always valid and non-null.
    class RHIMorphDeltaArena {
    public:
        KITE_API RHIMorphDeltaArena() = default;
        KITE_API ~RHIMorphDeltaArena();

        RHIMorphDeltaArena(const RHIMorphDeltaArena&) = delete;
        RHIMorphDeltaArena& operator=(const RHIMorphDeltaArena&) = delete;

        KITE_API bool Init(uint32_t initialDeltaCapacity = 256u, const char* debugName = "RHIMorphDeltaArena");
        KITE_API void Shutdown();

        KITE_API bool IsValid() const;

        KITE_API bool EnsureMeshUploaded(uint64_t meshKey,
                                           std::span<const RHIMorphCSRDelta> deltas,
                                           RHIMorphDeltaAllocation& outAlloc);

        KITE_API const RHIBuffer* GetArenaBuffer() const { return m_ArenaBuffer.IsValid() ? &m_ArenaBuffer : nullptr; }
        KITE_API nri::Descriptor* GetArenaSRV() const { return m_ArenaBuffer.GetSRV(); }
        KITE_API RHIMorphDeltaArenaStats GetStats() const;

    private:
        bool RecreateBufferForShadow();
        void PruneRetiredBuffers();

        std::string m_DebugName = "RHIMorphDeltaArena";
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        uint32_t m_InitialCapacity = 256u;
        uint32_t m_Capacity = 0u;
        uint64_t m_GrowthCount = 0ull;
        uint64_t m_TrackedTelemetryBytes = 0ull;
        RHIBuffer m_ArenaBuffer;
        std::vector<RHIBuffer> m_RetiredBuffers;
        std::vector<RHIMorphCSRDelta> m_ShadowDeltas;
        std::unordered_map<uint64_t, RHIMorphDeltaAllocation> m_Allocations;
    };

} // namespace Kite::RHI
