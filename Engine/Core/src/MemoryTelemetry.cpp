#include <Kite/MemoryTelemetry.hpp>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

namespace Kite {

    namespace {

        struct DomainCounters {
            uint32_t Id = 0;
            std::string Name;
            MemoryDomainKind Kind = MemoryDomainKind::PhysicalBacking;
            std::atomic<uint64_t> CurrentBytes{ 0 };
            std::atomic<uint64_t> PeakBytes{ 0 };
            std::atomic<uint64_t> AllocationCount{ 0 };
            std::atomic<uint64_t> FreeCount{ 0 };
        };

        void UpdateMaxAtomic(std::atomic<uint64_t>& target, uint64_t candidate) noexcept {
            uint64_t prev = target.load(std::memory_order_relaxed);
            while (candidate > prev &&
                   !target.compare_exchange_weak(prev, candidate, std::memory_order_relaxed, std::memory_order_relaxed)) {
            }
        }

        void RecordAllocOn(DomainCounters& d, uint64_t bytes) noexcept {
            const uint64_t after = d.CurrentBytes.fetch_add(bytes, std::memory_order_relaxed) + bytes;
            UpdateMaxAtomic(d.PeakBytes, after);
            d.AllocationCount.fetch_add(1ull, std::memory_order_relaxed);
        }

        void RecordFreeOn(DomainCounters& d, uint64_t bytes) noexcept {
            if (bytes > 0) {
                uint64_t cur = d.CurrentBytes.load(std::memory_order_relaxed);
                for (;;) {
                    const uint64_t next = (cur >= bytes) ? (cur - bytes) : 0ull;
                    if (d.CurrentBytes.compare_exchange_weak(cur, next, std::memory_order_relaxed, std::memory_order_relaxed)) {
                        break;
                    }
                }
            }
            d.FreeCount.fetch_add(1ull, std::memory_order_relaxed);
        }

        void SetGaugeOn(DomainCounters& d, uint64_t bytes) noexcept {
            d.CurrentBytes.store(bytes, std::memory_order_relaxed);
            UpdateMaxAtomic(d.PeakBytes, bytes);
        }

        std::atomic<bool> s_TelemetryDestroyed{ false };

        struct TelemetryState {
            mutable std::shared_mutex Mutex;
            std::vector<std::unique_ptr<DomainCounters>> Domains;
            std::unordered_map<std::string, uint32_t> NameToId;

            std::atomic<uint64_t> TotalPhysicalPeakBytes{ 0 };
            std::atomic<uint64_t> VRAMUsageBytes{ 0 };
            std::atomic<uint64_t> VRAMBudgetBytes{ 0 };
            std::atomic<bool> VRAMQueryValid{ false };
            std::atomic<bool> ShuttingDown{ false };

            TelemetryState() {
                s_TelemetryDestroyed.store(false, std::memory_order_release);
                InitBuiltinsLocked();
            }

            ~TelemetryState() {
                ShuttingDown.store(true, std::memory_order_release);
                s_TelemetryDestroyed.store(true, std::memory_order_release);
            }

            void AddBuiltin(MemoryDomain domain, const char* name, MemoryDomainKind kind) {
                auto entry = std::make_unique<DomainCounters>();
                entry->Id = static_cast<uint32_t>(domain);
                entry->Name = name;
                entry->Kind = kind;
                NameToId.emplace(entry->Name, entry->Id);
                Domains[entry->Id] = std::move(entry);
            }

            void InitBuiltinsLocked() {
                Domains.clear();
                NameToId.clear();
                Domains.resize(static_cast<size_t>(MemoryDomain::BuiltinCount));

                AddBuiltin(MemoryDomain::Core, "Core", MemoryDomainKind::PhysicalBacking);
                AddBuiltin(MemoryDomain::SceneECS, "SceneECS", MemoryDomainKind::PhysicalBacking);
                AddBuiltin(MemoryDomain::PhysicsTempAllocator, "PhysicsTempAllocator", MemoryDomainKind::PhysicalBacking);
                AddBuiltin(MemoryDomain::AnimationScratch, "AnimationScratch", MemoryDomainKind::PhysicalBacking);
                AddBuiltin(MemoryDomain::VFXPools, "VFXPools", MemoryDomainKind::PhysicalBacking);
                AddBuiltin(MemoryDomain::RHI_Buffers, "RHI_Buffers", MemoryDomainKind::PhysicalBacking);
                AddBuiltin(MemoryDomain::RHI_Textures, "RHI_Textures", MemoryDomainKind::PhysicalBacking);
                AddBuiltin(MemoryDomain::RHI_MemoryBlocks, "RHI_MemoryBlocks", MemoryDomainKind::PhysicalBacking);
                AddBuiltin(MemoryDomain::RenderExtractionScratch, "RenderExtractionScratch", MemoryDomainKind::PhysicalBacking);
                AddBuiltin(MemoryDomain::PoseSearchDatabase, "PoseSearchDatabase", MemoryDomainKind::PhysicalBacking);

                AddBuiltin(MemoryDomain::UnifiedGeometryArena, "UnifiedGeometryArena", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::NaniteFixedSlotPagePool, "NaniteFixedSlotPagePool", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::VSMPhysicalPagePool, "VSMPhysicalPagePool", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::VirtualSplatPool, "VirtualSplatPool", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::TessellationDiceQueue, "TessellationDiceQueue", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::TransientDeformedArena, "TransientDeformedArena", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::MorphDeltaBuffers, "MorphDeltaBuffers", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::VFXCurveLUTs, "VFXCurveLUTs", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::VFXVectorFields, "VFXVectorFields", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::RHITransientUnaliased, "RHITransientUnaliased", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::RHITransientAliased, "RHITransientAliased", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::RHIAccelerationStructures, "RHIAccelerationStructures", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::WaterSimulation, "WaterSimulation", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::WaterClipmap, "WaterClipmap", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::TerrainClipmap, "TerrainClipmap", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::TerrainDeformGrid, "TerrainDeformGrid", MemoryDomainKind::LogicalBreakdown);
                AddBuiltin(MemoryDomain::StaticHLODCache, "StaticHLODCache", MemoryDomainKind::LogicalBreakdown);
            }
        };

        TelemetryState& GetTelemetryState() {
            static TelemetryState s_State;
            return s_State;
        }

        void RefreshPhysicalPeak(TelemetryState& state) noexcept {
            uint64_t physicalSum = 0;
            for (const auto& d : state.Domains) {
                if (d && d->Kind == MemoryDomainKind::PhysicalBacking) {
                    physicalSum += d->CurrentBytes.load(std::memory_order_relaxed);
                }
            }
            UpdateMaxAtomic(state.TotalPhysicalPeakBytes, physicalSum);
        }

    } // namespace

    MemoryTelemetryRegistry& MemoryTelemetryRegistry::Get() {
        static MemoryTelemetryRegistry s_Instance;
        return s_Instance;
    }

    uint32_t MemoryTelemetryRegistry::RegisterCustomDomain(std::string_view name, MemoryDomainKind kind) {
        if (name.empty()) {
            return UINT32_MAX;
        }
        auto& state = GetTelemetryState();
        std::unique_lock<std::shared_mutex> lock(state.Mutex);
        const std::string key(name);
        if (const auto it = state.NameToId.find(key); it != state.NameToId.end()) {
            return it->second;
        }
        const uint32_t id = static_cast<uint32_t>(state.Domains.size());
        auto entry = std::make_unique<DomainCounters>();
        entry->Id = id;
        entry->Name = key;
        entry->Kind = kind;
        state.NameToId.emplace(key, id);
        state.Domains.push_back(std::move(entry));
        return id;
    }

    void MemoryTelemetryRegistry::RecordAlloc(MemoryDomain domain, uint64_t bytes) noexcept {
        RecordAlloc(static_cast<uint32_t>(domain), bytes);
    }

    void MemoryTelemetryRegistry::RecordAlloc(uint32_t domainId, uint64_t bytes) noexcept {
        if (s_TelemetryDestroyed.load(std::memory_order_acquire)) {
            return;
        }
        auto& state = GetTelemetryState();
        if (state.ShuttingDown.load(std::memory_order_acquire)) {
            return;
        }
        std::shared_lock<std::shared_mutex> lock(state.Mutex);
        if (domainId < state.Domains.size() && state.Domains[domainId]) {
            RecordAllocOn(*state.Domains[domainId], bytes);
            if (state.Domains[domainId]->Kind == MemoryDomainKind::PhysicalBacking) {
                RefreshPhysicalPeak(state);
            }
        }
    }

    void MemoryTelemetryRegistry::RecordFree(MemoryDomain domain, uint64_t bytes) noexcept {
        RecordFree(static_cast<uint32_t>(domain), bytes);
    }

    void MemoryTelemetryRegistry::RecordFree(uint32_t domainId, uint64_t bytes) noexcept {
        if (s_TelemetryDestroyed.load(std::memory_order_acquire)) {
            return;
        }
        auto& state = GetTelemetryState();
        if (state.ShuttingDown.load(std::memory_order_acquire)) {
            return;
        }
        std::shared_lock<std::shared_mutex> lock(state.Mutex);
        if (domainId < state.Domains.size() && state.Domains[domainId]) {
            RecordFreeOn(*state.Domains[domainId], bytes);
        }
    }

    void MemoryTelemetryRegistry::SetGauge(MemoryDomain domain, uint64_t bytes) noexcept {
        SetGauge(static_cast<uint32_t>(domain), bytes);
    }

    void MemoryTelemetryRegistry::SetGauge(uint32_t domainId, uint64_t bytes) noexcept {
        if (s_TelemetryDestroyed.load(std::memory_order_acquire)) {
            return;
        }
        auto& state = GetTelemetryState();
        if (state.ShuttingDown.load(std::memory_order_acquire)) {
            return;
        }
        std::shared_lock<std::shared_mutex> lock(state.Mutex);
        if (domainId < state.Domains.size() && state.Domains[domainId]) {
            SetGaugeOn(*state.Domains[domainId], bytes);
            if (state.Domains[domainId]->Kind == MemoryDomainKind::PhysicalBacking) {
                RefreshPhysicalPeak(state);
            }
        }
    }

    void MemoryTelemetryRegistry::SetVRAMInfo(uint64_t usageBytes, uint64_t budgetBytes, bool valid) noexcept {
        if (s_TelemetryDestroyed.load(std::memory_order_acquire)) {
            return;
        }
        auto& state = GetTelemetryState();
        state.VRAMUsageBytes.store(usageBytes, std::memory_order_relaxed);
        state.VRAMBudgetBytes.store(budgetBytes, std::memory_order_relaxed);
        state.VRAMQueryValid.store(valid, std::memory_order_release);
    }

    MemoryDomainStats MemoryTelemetryRegistry::GetDomainStats(MemoryDomain domain) const {
        return GetDomainStats(static_cast<uint32_t>(domain));
    }

    MemoryDomainStats MemoryTelemetryRegistry::GetDomainStats(uint32_t domainId) const {
        auto& state = GetTelemetryState();
        std::shared_lock<std::shared_mutex> lock(state.Mutex);
        if (domainId >= state.Domains.size() || !state.Domains[domainId]) {
            return {};
        }
        const auto& d = *state.Domains[domainId];
        MemoryDomainStats stats;
        stats.DomainId = d.Id;
        stats.Name = d.Name;
        stats.Kind = d.Kind;
        stats.CurrentBytes = d.CurrentBytes.load(std::memory_order_relaxed);
        stats.PeakBytes = d.PeakBytes.load(std::memory_order_relaxed);
        stats.AllocationCount = d.AllocationCount.load(std::memory_order_relaxed);
        stats.FreeCount = d.FreeCount.load(std::memory_order_relaxed);
        return stats;
    }

    MemoryTelemetrySnapshot MemoryTelemetryRegistry::GetSnapshot() const {
        auto& state = GetTelemetryState();
        std::shared_lock<std::shared_mutex> lock(state.Mutex);
        MemoryTelemetrySnapshot snap;
        snap.Domains.reserve(state.Domains.size());

        for (const auto& ptr : state.Domains) {
            if (!ptr) {
                continue;
            }
            MemoryDomainStats stats;
            stats.DomainId = ptr->Id;
            stats.Name = ptr->Name;
            stats.Kind = ptr->Kind;
            stats.CurrentBytes = ptr->CurrentBytes.load(std::memory_order_relaxed);
            stats.PeakBytes = ptr->PeakBytes.load(std::memory_order_relaxed);
            stats.AllocationCount = ptr->AllocationCount.load(std::memory_order_relaxed);
            stats.FreeCount = ptr->FreeCount.load(std::memory_order_relaxed);

            if (stats.Kind == MemoryDomainKind::PhysicalBacking) {
                snap.TotalPhysicalBytes += stats.CurrentBytes;
            } else {
                snap.TotalLogicalBytes += stats.CurrentBytes;
            }
            snap.Domains.push_back(std::move(stats));
        }

        UpdateMaxAtomic(state.TotalPhysicalPeakBytes, snap.TotalPhysicalBytes);
        snap.TotalPhysicalPeakBytes = state.TotalPhysicalPeakBytes.load(std::memory_order_relaxed);
        snap.VRAMUsageBytes = state.VRAMUsageBytes.load(std::memory_order_relaxed);
        snap.VRAMBudgetBytes = state.VRAMBudgetBytes.load(std::memory_order_relaxed);
        snap.VRAMQueryValid = state.VRAMQueryValid.load(std::memory_order_acquire);
        return snap;
    }

    void MemoryTelemetryRegistry::ResetForTests() {
        auto& state = GetTelemetryState();
        std::unique_lock<std::shared_mutex> lock(state.Mutex);
        state.ShuttingDown.store(false, std::memory_order_release);
        state.TotalPhysicalPeakBytes.store(0, std::memory_order_relaxed);
        state.VRAMUsageBytes.store(0, std::memory_order_relaxed);
        state.VRAMBudgetBytes.store(0, std::memory_order_relaxed);
        state.VRAMQueryValid.store(false, std::memory_order_release);
        state.InitBuiltinsLocked();
    }

    void MemoryTelemetryRegistry::Shutdown() {
        if (s_TelemetryDestroyed.load(std::memory_order_acquire)) {
            return;
        }
        auto& state = GetTelemetryState();
        state.ShuttingDown.store(true, std::memory_order_release);
    }

} // namespace Kite
