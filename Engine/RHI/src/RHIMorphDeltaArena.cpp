#include <Kite/RHI/RHIMorphDeltaArena.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/MemoryTelemetry.hpp>

#include <algorithm>
#include <string>

namespace Kite::RHI {

    RHIMorphDeltaArena::~RHIMorphDeltaArena() {
        Shutdown();
    }

    bool RHIMorphDeltaArena::Init(uint32_t initialDeltaCapacity, const char* debugName) {
        Shutdown();

        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources()) {
            return false;
        }

        m_DebugName = (debugName && debugName[0] != '\0') ? debugName : "RHIMorphDeltaArena";
        m_DeviceEpoch = device.GetEpoch();
        m_InitialCapacity = std::max<uint32_t>(16u, initialDeltaCapacity);
        m_Capacity = m_InitialCapacity;
        m_GrowthCount = 0ull;
        m_ShadowDeltas.assign(1u, RHIMorphCSRDelta{}); // Index 0 reserved as zero sentinel
        m_Allocations.clear();

        if (!RecreateBufferForShadow()) {
            Shutdown();
            return false;
        }

        m_Initialized = true;
        return true;
    }

    void RHIMorphDeltaArena::Shutdown() {
        m_Initialized = false;
        m_Allocations.clear();
        m_ShadowDeltas.clear();
        m_ArenaBuffer.Shutdown();
        m_RetiredBuffers.clear();
        m_Capacity = 0u;
        m_DeviceEpoch = 0ull;
        m_GrowthCount = 0ull;
        if (m_TrackedTelemetryBytes > 0ull) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::MorphDeltaBuffers, m_TrackedTelemetryBytes);
            m_TrackedTelemetryBytes = 0ull;
        }
    }

    bool RHIMorphDeltaArena::IsValid() const {
        return m_Initialized && m_ArenaBuffer.IsValid() &&
               RHIDevice::Get().GetEpoch() == m_DeviceEpoch;
    }

    bool RHIMorphDeltaArena::RecreateBufferForShadow() {
        const uint32_t needed = static_cast<uint32_t>(std::max<size_t>(m_ShadowDeltas.size(), 1u));
        uint32_t newCap = std::max<uint32_t>(m_InitialCapacity, m_Capacity);
        while (newCap < needed) {
            if (newCap > (1u << 29u)) {
                return false;
            }
            newCap *= 2u;
        }

        const std::string bufName = m_DebugName + "_Gen" + std::to_string(m_GrowthCount);
        RHIBuffer candidate;
        if (!candidate.Init(RHIBufferDesc::Structured(
                newCap,
                static_cast<uint32_t>(sizeof(RHIMorphCSRDelta)),
                false,
                RHIMemoryLocation::HostUpload,
                bufName))) {
            return false;
        }

        const uint64_t uploadBytes = static_cast<uint64_t>(m_ShadowDeltas.size()) * sizeof(RHIMorphCSRDelta);
        if (uploadBytes > 0ull && !candidate.UpdateData(m_ShadowDeltas.data(), uploadBytes, 0ull)) {
            candidate.Shutdown();
            return false;
        }

        if (m_ArenaBuffer.IsValid()) {
            m_RetiredBuffers.push_back(std::move(m_ArenaBuffer));
            ++m_GrowthCount;
        }
        m_ArenaBuffer = std::move(candidate);
        m_Capacity = newCap;
        const uint64_t nextBytes = static_cast<uint64_t>(m_Capacity) * sizeof(RHIMorphCSRDelta);
        if (nextBytes > m_TrackedTelemetryBytes) {
            MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::MorphDeltaBuffers, nextBytes - m_TrackedTelemetryBytes);
            m_TrackedTelemetryBytes = nextBytes;
        } else if (nextBytes < m_TrackedTelemetryBytes) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::MorphDeltaBuffers, m_TrackedTelemetryBytes - nextBytes);
            m_TrackedTelemetryBytes = nextBytes;
        }
        return true;
    }

    void RHIMorphDeltaArena::PruneRetiredBuffers() {
        if (m_RetiredBuffers.empty()) {
            return;
        }
        auto& device = RHIDevice::Get();
        device.PollCompletedSubmissions();
        const auto& resources = device.GetResources();
        m_RetiredBuffers.erase(
            std::remove_if(m_RetiredBuffers.begin(), m_RetiredBuffers.end(),
                           [&](const RHIBuffer& buf) {
                               return !buf.IsValid() || !resources.IsInUse(buf.AcquireLease());
                           }),
            m_RetiredBuffers.end());
    }

    bool RHIMorphDeltaArena::EnsureMeshUploaded(uint64_t meshKey,
                                                  std::span<const RHIMorphCSRDelta> deltas,
                                                  RHIMorphDeltaAllocation& outAlloc) {
        outAlloc = {};
        if (meshKey == 0ull || deltas.empty()) {
            return true;
        }

        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources()) {
            return false;
        }
        if (!m_Initialized || device.GetEpoch() != m_DeviceEpoch) {
            if (!Init(m_InitialCapacity, m_DebugName.c_str())) {
                return false;
            }
        }

        PruneRetiredBuffers();

        if (const auto it = m_Allocations.find(meshKey); it != m_Allocations.end()) {
            if (it->second.Valid && it->second.DeltaCount == static_cast<uint32_t>(deltas.size())) {
                outAlloc = it->second;
                return true;
            }
        }

        const uint64_t nextEnd64 = static_cast<uint64_t>(m_ShadowDeltas.size()) + static_cast<uint64_t>(deltas.size());
        if (nextEnd64 > (1ull << 24u) - 1ull) {
            return false;
        }

        const uint32_t baseOffset = static_cast<uint32_t>(m_ShadowDeltas.size());
        const uint32_t deltaCount = static_cast<uint32_t>(deltas.size());
        m_ShadowDeltas.insert(m_ShadowDeltas.end(), deltas.begin(), deltas.end());

        if (static_cast<uint32_t>(nextEnd64) > m_Capacity || !m_ArenaBuffer.IsValid()) {
            if (!RecreateBufferForShadow()) {
                m_ShadowDeltas.resize(baseOffset);
                return false;
            }
        } else {
            const uint64_t byteOffset = static_cast<uint64_t>(baseOffset) * sizeof(RHIMorphCSRDelta);
            const uint64_t uploadBytes = static_cast<uint64_t>(deltaCount) * sizeof(RHIMorphCSRDelta);
            if (!m_ArenaBuffer.UpdateData(deltas.data(), uploadBytes, byteOffset)) {
                m_ShadowDeltas.resize(baseOffset);
                return false;
            }
        }

        outAlloc.BaseDeltaOffset = baseOffset;
        outAlloc.DeltaCount = deltaCount;
        outAlloc.Valid = true;
        m_Allocations[meshKey] = outAlloc;
        return true;
    }

    RHIMorphDeltaArenaStats RHIMorphDeltaArena::GetStats() const {
        RHIMorphDeltaArenaStats stats;
        stats.CachedMeshCount = static_cast<uint32_t>(m_Allocations.size());
        stats.UsedDeltaCount = static_cast<uint32_t>(m_ShadowDeltas.size());
        stats.CapacityDeltaCount = m_Capacity;
        stats.CapacityBytes = static_cast<uint64_t>(m_Capacity) * sizeof(RHIMorphCSRDelta);
        stats.GrowthCount = m_GrowthCount;
        stats.Initialized = m_Initialized;
        return stats;
    }

} // namespace Kite::RHI
