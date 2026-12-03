#pragma once
#include <Kite/Export.hpp>

#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace Kite {

    struct MaterialGraphCompileRequest {
        uint64_t WorkingRevision = 0;
        uint64_t DeviceEpoch = 0;
        MaterialGraphTarget Target;
        MaterialGraphDocument Document;
        MaterialNodeRegistry NodeRegistry = MaterialNodeRegistry::Builtins();
        MaterialHLSLRegistry HLSLRegistry = MaterialHLSLRegistry::Builtins();
        bool ResolveResources = true;
    };

    struct MaterialGraphCompileResult {
        uint64_t JobID = 0;
        uint64_t WorkingRevision = 0;
        uint64_t DeviceEpoch = 0;
        uint64_t DocumentIdentity = 0;
        MaterialGraphTarget Target;
        bool Success = false;
        CompiledMaterialGraphProgram Program;
        MaterialGraphResourceSet Resources;
        MaterialGraphDiagnostic Error;
        std::vector<MaterialGraphDiagnostic> Warnings;
    };

    // Snapshot-based asynchronous compiler for Material Graph Studio previews.
    // The background worker compiles strictly from immutable document/registry
    // copies via mutex-synchronized shader compiler singletons and CPU resource
    // decoding, never touching live authoring sessions or GPU RHI resources.
    // Native GPU finalization happens on the RHI owner thread via FinalizeGeneration.
    class MaterialGraphCompileQueue {
    public:
        KITE_API MaterialGraphCompileQueue();
        KITE_API ~MaterialGraphCompileQueue();

        MaterialGraphCompileQueue(const MaterialGraphCompileQueue&) = delete;
        MaterialGraphCompileQueue& operator=(const MaterialGraphCompileQueue&) = delete;

        // Enqueues an immutable compile snapshot, superseding any not-yet-started
        // older job. Returns the monotonic JobID assigned to this submission.
        KITE_API uint64_t Enqueue(MaterialGraphCompileRequest request);

        // Marks any active or pending work as superseded so its results will be discarded.
        KITE_API void CancelAll();

        // Stops and joins the background worker thread safely.
        KITE_API void Shutdown();

        // Drains finished compile results since the last poll on the calling thread.
        // Superseded jobs already discarded before completion are not returned.
        KITE_API bool PollCompleted(std::vector<MaterialGraphCompileResult>& outResults);

        // Blocks until all queued and active background compilation finishes.
        KITE_API void WaitForIdle();

        KITE_API bool HasPendingWork() const;
        uint64_t LatestJobID() const noexcept { return m_LatestJobID.load(std::memory_order_acquire); }
        uint64_t ActiveJobID() const noexcept { return m_ActiveJobID.load(std::memory_order_acquire); }
        uint64_t DiscardedStaleCount() const noexcept { return m_DiscardedStaleCount.load(std::memory_order_acquire); }

        // Computes a canonical content key excluding layout-only fields (EditorPosition
        // and source locations) so dragging nodes avoids spurious shader recompilation.
        KITE_API static std::string ComputeSemanticFingerprint(const MaterialGraphDocument& document);

        // Finalizes an already CPU-compiled artifact on the RHI owner thread when
        // Target.Native is true, preserving previousCompatible untouched on failure.
        KITE_API static bool FinalizeGeneration(const MaterialGraphDocument& document,
                                       const MaterialGraphCompileResult& result,
                                       const MaterialGraphReadyGeneration* previousCompatible,
                                       std::shared_ptr<const MaterialGraphReadyGeneration>& outGeneration,
                                       MaterialGraphDiagnostic* outError = nullptr);

    private:
        struct PendingJob {
            uint64_t JobID = 0;
            MaterialGraphCompileRequest Request;
        };

        KITE_API void WorkerLoop();
        KITE_API std::optional<MaterialGraphCompileResult> ExecuteJob(const PendingJob& job);

        mutable std::mutex m_Mutex;
        std::condition_variable m_WorkCV;
        std::condition_variable m_IdleCV;
        std::thread m_Worker;
        bool m_Stop = false;
        bool m_WorkerActive = false;
        uint64_t m_NextJobID = 0;
        std::atomic<uint64_t> m_LatestJobID{0};
        std::atomic<uint64_t> m_ActiveJobID{0};
        std::atomic<uint64_t> m_DiscardedStaleCount{0};
        std::optional<PendingJob> m_Pending;
        std::vector<MaterialGraphCompileResult> m_Completed;
    };

} // namespace Kite
