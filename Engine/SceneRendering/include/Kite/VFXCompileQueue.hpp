#pragma once
#include <Kite/Export.hpp>

#include <Kite/VFXHlslGenerator.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite {

    struct VFXCompileTarget {
        RHI::RHIShaderFormat Format = RHI::RHIShaderFormat::DXIL;
        RHI::RHIType Backend = RHI::RHIType::Direct3D12;
        bool Native = true;

        bool operator==(const VFXCompileTarget&) const = default;
    };

    struct VFXCompileRequest {
        uint64_t AssetUUID = 0ull;
        uint64_t SemanticRevision = 0ull;
        uint64_t DeviceEpoch = 0ull;
        uint64_t SessionID = 0ull;
        std::string EmitterId;
        VFXCompileTarget Target{};
        ParticleEffectDefinition EffectSnapshot;
        uint32_t ArtificialDelayMsForTest = 0u;
    };

    struct VFXCompileResult {
        uint64_t JobID = 0ull;
        uint64_t AssetUUID = 0ull;
        uint64_t SemanticRevision = 0ull;
        uint64_t DeviceEpoch = 0ull;
        uint64_t SessionID = 0ull;
        uint64_t StructuralHash = 0ull;
        std::string EmitterId;
        std::string PrewarmKey;
        VFXCompileTarget Target{};
        bool UsesCustomShader = false;
        bool Success = false;
        bool CacheHit = false;
        RHI::RHIShaderBytecode SpawnCS;
        RHI::RHIShaderBytecode UpdateAndCompactCS;
        std::vector<VFXGraphDiagnostic> Diagnostics;
    };

    struct VFXReadyGeneration {
        uint64_t GenerationID = 0ull;
        uint64_t AssetUUID = 0ull;
        uint64_t SemanticRevision = 0ull;
        uint64_t DeviceEpoch = 0ull;
        uint64_t StructuralHash = 0ull;
        std::string EmitterId;
        std::string PrewarmKey;
        bool UsesCustomShader = false;
        RHI::RHIShaderBytecode SpawnCS;
        RHI::RHIShaderBytecode UpdateAndCompactCS;
        nri::Pipeline* SpawnPipeline = nullptr;
        nri::Pipeline* UpdateAndCompactPipeline = nullptr;
    };

    // Snapshot-based asynchronous compiler for Hybrid VFX Graph compute shaders.
    // Background workers compile SM 6.0 DXIL/SPIR-V via thread-safe RHIShaderCompiler
    // from immutable snapshots without touching live documents or native PSOs.
    // Native PSO finalization happens exclusively on the RHI owner thread.
    class VFXCompileQueue {
    public:
        VFXCompileQueue() = default;
        ~VFXCompileQueue() { Shutdown(); }

        VFXCompileQueue(const VFXCompileQueue&) = delete;
        VFXCompileQueue& operator=(const VFXCompileQueue&) = delete;

        KITE_API uint64_t Enqueue(VFXCompileRequest request);
        KITE_API void CancelSession(uint64_t sessionId);
        KITE_API void ReopenSession(uint64_t sessionId);
        KITE_API bool IsSessionCancelled(uint64_t sessionId) const;
        KITE_API void CancelAll();
        KITE_API void Shutdown();

        KITE_API bool PollCompleted(std::vector<VFXCompileResult>& outResults);
        KITE_API void WaitForIdle();
        KITE_API bool HasPendingWork() const;

        uint64_t LatestJobID() const noexcept { return m_LatestJobID.load(std::memory_order_acquire); }
        uint64_t DiscardedStaleCount() const noexcept { return m_DiscardedStaleCount.load(std::memory_order_acquire); }
        uint64_t ShaderCompileCount() const noexcept { return m_ShaderCompileCount.load(std::memory_order_acquire); }
        uint64_t ShaderCacheHitCount() const noexcept { return m_ShaderCacheHitCount.load(std::memory_order_acquire); }

        KITE_API static bool FinalizeGeneration(const VFXCompileResult& result,
                                       uint64_t activeDeviceEpoch,
                                       const RHI::RHIPipelineLayout* computeLayout,
                                       std::shared_ptr<const VFXReadyGeneration>& outGeneration,
                                       std::vector<VFXGraphDiagnostic>* outDiagnostics = nullptr);

    private:
        struct StreamKey {
            uint64_t AssetUUID = 0ull;
            std::string EmitterId;
            bool operator==(const StreamKey&) const = default;
        };
        struct StreamKeyHash {
            size_t operator()(const StreamKey& k) const noexcept {
                return std::hash<uint64_t>{}(k.AssetUUID) ^ (std::hash<std::string>{}(k.EmitterId) * 0x9e3779b97f4a7c15ull);
            }
        };

        struct CacheKey {
            uint64_t StructuralHash = 0ull;
            RHI::RHIShaderFormat Format = RHI::RHIShaderFormat::DXIL;
            bool operator==(const CacheKey&) const = default;
        };
        struct CacheKeyHash {
            size_t operator()(const CacheKey& k) const noexcept {
                return std::hash<uint64_t>{}(k.StructuralHash) ^ (static_cast<size_t>(k.Format) * 0x9e3779b97f4a7c15ull);
            }
        };

        struct CachedBytecodePair {
            RHI::RHIShaderBytecode SpawnCS;
            RHI::RHIShaderBytecode UpdateAndCompactCS;
        };

        struct PendingJob {
            uint64_t JobID = 0ull;
            VFXCompileRequest Request;
        };

        KITE_API void WorkerLoop();
        KITE_API bool IsJobStaleLocked(const PendingJob& job) const;
        KITE_API VFXCompileResult ExecuteJob(const PendingJob& job, bool& outDiscarded);

        mutable std::mutex m_Mutex;
        std::condition_variable m_WorkCV;
        std::condition_variable m_IdleCV;
        std::thread m_Worker;
        bool m_Stop = false;
        bool m_WorkerActive = false;
        uint64_t m_NextJobID = 0ull;
        std::atomic<uint64_t> m_LatestJobID{0ull};
        std::atomic<uint64_t> m_DiscardedStaleCount{0ull};
        std::atomic<uint64_t> m_ShaderCompileCount{0ull};
        std::atomic<uint64_t> m_ShaderCacheHitCount{0ull};

        std::unordered_map<StreamKey, uint64_t, StreamKeyHash> m_LatestRevisionByStream;
        std::unordered_set<uint64_t> m_CancelledSessions;
        std::unordered_map<CacheKey, CachedBytecodePair, CacheKeyHash> m_BytecodeCache;
        std::deque<PendingJob> m_PendingQueue;
        std::vector<VFXCompileResult> m_Completed;
    };

    // Owner-thread state tracker for active custom GPU generations.
    // Preserves the last valid VFXReadyGeneration across valid -> invalid -> valid edits
    // and rejects stale SemanticRevision or DeviceEpoch arrivals cleanly.
    class VFXGenerationStore {
    public:
        KITE_API bool AcceptResult(const VFXCompileResult& result,
                          uint64_t activeDeviceEpoch,
                          const RHI::RHIPipelineLayout* computeLayout,
                          const VFXCompileQueue* queue = nullptr);

        KITE_API void OnDeviceEpochChanged(uint64_t newEpoch);
        KITE_API void RemoveEmitter(uint64_t assetUUID, const std::string& emitterId);
        KITE_API void Clear();

        KITE_API std::shared_ptr<const VFXReadyGeneration> GetActiveGeneration(uint64_t assetUUID,
                                                                      const std::string& emitterId) const;
        KITE_API const std::vector<VFXGraphDiagnostic>& GetLatestDiagnostics(uint64_t assetUUID,
                                                                    const std::string& emitterId) const;
        uint64_t OutOfOrderDiscardCount() const noexcept { return m_OutOfOrderDiscards; }
        uint64_t StaleEpochDiscardCount() const noexcept { return m_StaleEpochDiscards; }

    private:
        struct StreamKey {
            uint64_t AssetUUID = 0ull;
            std::string EmitterId;
            bool operator==(const StreamKey&) const = default;
        };
        struct StreamKeyHash {
            size_t operator()(const StreamKey& k) const noexcept {
                return std::hash<uint64_t>{}(k.AssetUUID) ^ (std::hash<std::string>{}(k.EmitterId) * 0x9e3779b97f4a7c15ull);
            }
        };
        struct Entry {
            uint64_t HighestAcceptedOrFailedRevision = 0ull;
            std::shared_ptr<const VFXReadyGeneration> ActiveGeneration;
            std::vector<VFXGraphDiagnostic> LatestDiagnostics;
        };

        std::unordered_map<StreamKey, Entry, StreamKeyHash> m_Entries;
        uint64_t m_OutOfOrderDiscards = 0ull;
        uint64_t m_StaleEpochDiscards = 0ull;
    };

} // namespace Kite
