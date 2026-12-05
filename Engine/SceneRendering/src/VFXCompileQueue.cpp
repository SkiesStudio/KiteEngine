#include <Kite/VFXCompileQueue.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

namespace Kite {

    namespace {
        std::atomic<uint64_t> s_NextReadyGenerationId{1ull};
    }

    uint64_t VFXCompileQueue::Enqueue(VFXCompileRequest request) {
        uint64_t jobId = 0ull;
        bool shouldDispatch = false;
        bool useJobSystem = false;
        {
            std::scoped_lock lock(m_Mutex);
            if (m_Stop) {
                return 0ull;
            }
            if (request.SessionID != 0ull) {
                m_CancelledSessions.erase(request.SessionID);
            }

            const StreamKey sk{request.AssetUUID, request.EmitterId};
            const auto revIt = m_LatestRevisionByStream.find(sk);
            if (revIt != m_LatestRevisionByStream.end() && request.SemanticRevision < revIt->second) {
                m_DiscardedStaleCount.fetch_add(1ull, std::memory_order_relaxed);
                return 0ull;
            }
            m_LatestRevisionByStream[sk] = request.SemanticRevision;

            // Coalesce/supersede any queued unstarted job for the same (AssetUUID, EmitterId) stream.
            for (auto it = m_PendingQueue.begin(); it != m_PendingQueue.end();) {
                if (it->Request.AssetUUID == request.AssetUUID &&
                    it->Request.EmitterId == request.EmitterId) {
                    m_DiscardedStaleCount.fetch_add(1ull, std::memory_order_relaxed);
                    it = m_PendingQueue.erase(it);
                } else {
                    ++it;
                }
            }

            std::erase_if(m_InFlightHandles, [](const JobHandle& h) { return !h.IsValid() || h.IsComplete(); });

            jobId = ++m_NextJobID;
            m_LatestJobID.store(jobId, std::memory_order_release);
            m_PendingQueue.push_back(PendingJob{jobId, std::move(request)});

            useJobSystem = JobSystem::IsInitialized();
            const uint32_t dedicatedWorkers = useJobSystem ? JobSystem::GetDedicatedWorkerThreadCount() : 0u;
            const uint32_t maxWorkers = useJobSystem
                ? ((dedicatedWorkers > 0u) ? std::clamp(dedicatedWorkers, 1u, 4u) : 1u)
                : 1u;
            if (m_ActiveWorkers < maxWorkers) {
                ++m_ActiveWorkers;
                shouldDispatch = true;
            }
        }

        if (shouldDispatch) {
            if (useJobSystem) {
                JobHandle handle = JobSystem::Dispatch([this]() { WorkerLoop(); });
                if (handle.IsValid()) {
                    std::scoped_lock lock(m_Mutex);
                    if (!m_Stop) {
                        m_InFlightHandles.push_back(std::move(handle));
                    }
                } else {
                    {
                        std::scoped_lock lock(m_Mutex);
                        if (m_ActiveWorkers > 0u) --m_ActiveWorkers;
                        m_IdleCV.notify_all();
                    }
                    WorkerLoop();
                }
            } else {
                // Active worker count was already incremented under m_Mutex; WorkerLoop()'s ActiveGuard decrements it on exit.
                WorkerLoop();
            }
        }
        return jobId;
    }

    void VFXCompileQueue::CancelSession(uint64_t sessionId) {
        if (sessionId == 0ull) return;
        std::scoped_lock lock(m_Mutex);
        m_CancelledSessions.insert(sessionId);

        for (auto it = m_PendingQueue.begin(); it != m_PendingQueue.end();) {
            if (it->Request.SessionID == sessionId) {
                m_DiscardedStaleCount.fetch_add(1ull, std::memory_order_relaxed);
                it = m_PendingQueue.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = m_Completed.begin(); it != m_Completed.end();) {
            if (it->SessionID == sessionId) {
                m_DiscardedStaleCount.fetch_add(1ull, std::memory_order_relaxed);
                it = m_Completed.erase(it);
            } else {
                ++it;
            }
        }
    }

    void VFXCompileQueue::ReopenSession(uint64_t sessionId) {
        if (sessionId == 0ull) return;
        std::scoped_lock lock(m_Mutex);
        m_CancelledSessions.erase(sessionId);
    }

    bool VFXCompileQueue::IsSessionCancelled(uint64_t sessionId) const {
        if (sessionId == 0ull) return false;
        std::scoped_lock lock(m_Mutex);
        return m_CancelledSessions.find(sessionId) != m_CancelledSessions.end();
    }

    void VFXCompileQueue::CancelAll() {
        std::scoped_lock lock(m_Mutex);
        m_DiscardedStaleCount.fetch_add(m_PendingQueue.size() + m_Completed.size(), std::memory_order_relaxed);
        m_PendingQueue.clear();
        m_Completed.clear();
        m_LatestJobID.store(++m_NextJobID, std::memory_order_release);
    }

    void VFXCompileQueue::Shutdown() {
        std::vector<JobHandle> handles;
        {
            std::scoped_lock lock(m_Mutex);
            m_DiscardedStaleCount.fetch_add(m_PendingQueue.size() + m_Completed.size(), std::memory_order_relaxed);
            m_PendingQueue.clear();
            m_Completed.clear();
            m_BytecodeCache.clear();
            m_LatestJobID.store(++m_NextJobID, std::memory_order_release);
            m_Stop = true;
            handles.swap(m_InFlightHandles);
        }
        for (auto& h : handles) {
            if (h.IsValid()) {
                h.Wait();
            }
        }
        std::unique_lock lock(m_Mutex);
        m_IdleCV.wait(lock, [&] { return m_ActiveWorkers == 0u; });
    }

    bool VFXCompileQueue::PollCompleted(std::vector<VFXCompileResult>& outResults) {
        outResults.clear();
        std::scoped_lock lock(m_Mutex);
        std::erase_if(m_InFlightHandles, [](const JobHandle& h) { return !h.IsValid() || h.IsComplete(); });
        if (m_Completed.empty()) {
            return false;
        }
        outResults.swap(m_Completed);
        return true;
    }

    void VFXCompileQueue::WaitForIdle() {
        while (true) {
            std::vector<JobHandle> handles;
            {
                std::scoped_lock lock(m_Mutex);
                std::erase_if(m_InFlightHandles, [](const JobHandle& h) { return !h.IsValid() || h.IsComplete(); });
                if (m_Stop || (m_PendingQueue.empty() && m_ActiveWorkers == 0u && m_InFlightHandles.empty())) {
                    return;
                }
                handles = m_InFlightHandles;
            }
            for (auto& h : handles) {
                if (h.IsValid() && !h.IsComplete()) {
                    h.Wait();
                }
            }
            std::unique_lock lock(m_Mutex);
            if (!m_PendingQueue.empty() && m_ActiveWorkers == 0u && !m_Stop) {
                continue;
            }
            m_IdleCV.wait(lock, [&] {
                return m_Stop || (m_PendingQueue.empty() && m_ActiveWorkers == 0u);
            });
            return;
        }
    }

    bool VFXCompileQueue::HasPendingWork() const {
        std::scoped_lock lock(m_Mutex);
        return !m_PendingQueue.empty() || m_ActiveWorkers > 0u || !m_Completed.empty();
    }

    bool VFXCompileQueue::IsJobStaleLocked(const PendingJob& job) const {
        if (m_Stop) return true;
        if (job.Request.SessionID != 0ull &&
            m_CancelledSessions.find(job.Request.SessionID) != m_CancelledSessions.end()) {
            return true;
        }
        const StreamKey sk{job.Request.AssetUUID, job.Request.EmitterId};
        const auto it = m_LatestRevisionByStream.find(sk);
        if (it != m_LatestRevisionByStream.end() && job.Request.SemanticRevision < it->second) {
            return true;
        }
        return false;
    }

    void VFXCompileQueue::WorkerLoop() {
        struct ActiveGuard {
            VFXCompileQueue* Self;
            ~ActiveGuard() {
                std::scoped_lock lock(Self->m_Mutex);
                if (Self->m_ActiveWorkers > 0u) {
                    --Self->m_ActiveWorkers;
                }
                Self->m_IdleCV.notify_all();
            }
        } activeGuard{ this };

        while (true) {
            PendingJob job;
            {
                std::scoped_lock lock(m_Mutex);
                if (m_Stop || m_PendingQueue.empty()) {
                    return;
                }
                job = std::move(m_PendingQueue.front());
                m_PendingQueue.pop_front();
                if (IsJobStaleLocked(job)) {
                    m_DiscardedStaleCount.fetch_add(1ull, std::memory_order_relaxed);
                    continue;
                }
            }

            bool discarded = false;
            VFXCompileResult res = ExecuteJob(job, discarded);

            {
                std::scoped_lock lock(m_Mutex);
                if (!m_Stop) {
                    if (discarded || IsJobStaleLocked(job)) {
                        m_DiscardedStaleCount.fetch_add(1ull, std::memory_order_relaxed);
                    } else {
                        m_Completed.push_back(std::move(res));
                    }
                }
            }
        }
    }

    VFXCompileResult VFXCompileQueue::ExecuteJob(const PendingJob& job, bool& outDiscarded) {
        outDiscarded = false;
        VFXCompileResult out{};
        out.JobID = job.JobID;
        out.AssetUUID = job.Request.AssetUUID;
        out.SemanticRevision = job.Request.SemanticRevision;
        out.DeviceEpoch = job.Request.DeviceEpoch;
        out.SessionID = job.Request.SessionID;
        out.EmitterId = job.Request.EmitterId;
        out.Target = job.Request.Target;

        auto checkStale = [&]() -> bool {
            std::scoped_lock lock(m_Mutex);
            return IsJobStaleLocked(job);
        };

        if (checkStale()) {
            outDiscarded = true;
            return out;
        }

        if (job.Request.ArtificialDelayMsForTest > 0u) {
            const uint32_t totalMs = job.Request.ArtificialDelayMsForTest;
            const uint32_t stepMs = 5u;
            for (uint32_t elapsed = 0u; elapsed < totalMs; elapsed += stepMs) {
                std::this_thread::sleep_for(std::chrono::milliseconds(std::min(stepMs, totalMs - elapsed)));
                if (checkStale()) {
                    outDiscarded = true;
                    return out;
                }
            }
        }

        const EmitterDefinition* emitter = job.Request.EffectSnapshot.FindEmitter(job.Request.EmitterId);
        if (!emitter) {
            if (!job.Request.EffectSnapshot.Emitters.empty()) {
                emitter = &job.Request.EffectSnapshot.Emitters[0];
            } else {
                out.Diagnostics.push_back({
                    VFXDiagnosticSeverity::Error,
                    job.Request.SemanticRevision,
                    job.Request.EmitterId,
                    "",
                    "",
                    "VFX_COMPILE_MISSING_EMITTER",
                    "Requested emitter does not exist in snapshot."
                });
                return out;
            }
        }

        VFXCompiledEmitterIR ir;
        std::vector<VFXGraphDiagnostic> irDiags;
        if (!VFXEffectCompiler::CompileEmitter(
                job.Request.EffectSnapshot, *emitter, job.Request.SemanticRevision, ir, irDiags)) {
            out.StructuralHash = ir.StructuralHash;
            out.PrewarmKey = ir.PrewarmKey;
            out.Diagnostics = std::move(irDiags);
            return out;
        }

        out.StructuralHash = ir.StructuralHash;
        out.PrewarmKey = ir.PrewarmKey;
        out.UsesCustomShader = ir.UsesCustomShader;

        if (!ir.UsesCustomShader || !job.Request.Target.Native) {
            out.Success = true;
            return out;
        }

        // Check bytecode cache keyed by (StructuralHash, ShaderFormat) — layout edits hit cache cleanly!
        {
            std::scoped_lock lock(m_Mutex);
            const auto cit = m_BytecodeCache.find(CacheKey{ir.StructuralHash, job.Request.Target.Format});
            if (cit != m_BytecodeCache.end()) {
                out.SpawnCS = cit->second.SpawnCS;
                out.UpdateAndCompactCS = cit->second.UpdateAndCompactCS;
                out.CacheHit = true;
                out.Success = true;
                m_ShaderCacheHitCount.fetch_add(1ull, std::memory_order_relaxed);
                return out;
            }
        }

        const VFXHlslGenerateResult gen = VFXHlslGenerator::GenerateComputeShader(ir);
        if (!gen.Success) {
            out.Diagnostics.push_back({
                VFXDiagnosticSeverity::Error,
                job.Request.SemanticRevision,
                emitter->Id,
                "",
                "",
                "VFX_COMPILE_HLSL_GEN_FAILED",
                gen.Error
            });
            return out;
        }

        if (checkStale()) {
            outDiscarded = true;
            return out;
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();

        auto compileEntry = [&](const char* entryName, RHI::RHIShaderBytecode& outBc) -> bool {
            RHI::RHIShaderCompileDesc desc{};
            desc.Source = gen.HlslSource;
            desc.SourcePath = "Generated/" + ir.PrewarmKey + ".hlsl";
            desc.EntryPoint = entryName;
            desc.Stage = RHI::RHIShaderStage::Compute;
            desc.Format = job.Request.Target.Format;
            desc.ShaderModel = "6_0";
            desc.HLSLVersion = "2021";
            desc.EnableVulkanDXLayout = true;
            const auto cRes = compiler.Compile(desc);
            if (!cRes.Success || !cRes.Bytecode.IsValid()) {
                out.Diagnostics.push_back({
                    VFXDiagnosticSeverity::Error,
                    job.Request.SemanticRevision,
                    emitter->Id,
                    "",
                    "",
                    "VFX_COMPILE_DXC_FAILED",
                    std::string(entryName) + ": " + cRes.ErrorMessage
                });
                return false;
            }
            outBc = cRes.Bytecode;
            return true;
        };

        m_ShaderCompileCount.fetch_add(1ull, std::memory_order_relaxed);

        RHI::RHIShaderBytecode spawnBc, updateBc;
        if (!compileEntry("SpawnCS", spawnBc)) {
            return out;
        }
        if (checkStale()) {
            outDiscarded = true;
            return out;
        }
        if (!compileEntry("UpdateAndCompactCS", updateBc)) {
            return out;
        }

        {
            std::scoped_lock lock(m_Mutex);
            if (IsJobStaleLocked(job)) {
                outDiscarded = true;
                return out;
            }
            m_BytecodeCache[CacheKey{ir.StructuralHash, job.Request.Target.Format}] =
                CachedBytecodePair{spawnBc, updateBc};
        }

        out.SpawnCS = std::move(spawnBc);
        out.UpdateAndCompactCS = std::move(updateBc);
        out.Success = true;
        return out;
    }

    bool VFXCompileQueue::FinalizeGeneration(const VFXCompileResult& result,
                                             uint64_t activeDeviceEpoch,
                                             const RHI::RHIPipelineLayout* computeLayout,
                                             std::shared_ptr<const VFXReadyGeneration>& outGeneration,
                                             std::vector<VFXGraphDiagnostic>* outDiagnostics) {
        outGeneration.reset();
        if (result.DeviceEpoch != activeDeviceEpoch) {
            if (outDiagnostics) {
                outDiagnostics->push_back({
                    VFXDiagnosticSeverity::Warning,
                    result.SemanticRevision,
                    result.EmitterId,
                    "",
                    "",
                    "VFX_COMPILE_STALE_EPOCH",
                    "Discarded compiled VFX generation from an obsolete DeviceEpoch."
                });
            }
            return false;
        }
        if (!result.Success) {
            if (outDiagnostics) {
                *outDiagnostics = result.Diagnostics;
            }
            return false;
        }

        auto gen = std::make_shared<VFXReadyGeneration>();
        gen->GenerationID = s_NextReadyGenerationId.fetch_add(1ull, std::memory_order_relaxed);
        gen->AssetUUID = result.AssetUUID;
        gen->SemanticRevision = result.SemanticRevision;
        gen->DeviceEpoch = result.DeviceEpoch;
        gen->StructuralHash = result.StructuralHash;
        gen->EmitterId = result.EmitterId;
        gen->PrewarmKey = result.PrewarmKey;
        gen->UsesCustomShader = result.UsesCustomShader;
        gen->SpawnCS = result.SpawnCS;
        gen->UpdateAndCompactCS = result.UpdateAndCompactCS;

        if (result.UsesCustomShader && result.Target.Native) {
            if (!computeLayout || !result.SpawnCS.IsValid() || !result.UpdateAndCompactCS.IsValid()) {
                if (outDiagnostics) {
                    outDiagnostics->push_back({
                        VFXDiagnosticSeverity::Error,
                        result.SemanticRevision,
                        result.EmitterId,
                        "",
                        "",
                        "VFX_COMPILE_PSO_MISSING_INPUTS",
                        "Cannot finalize custom VFX compute pipeline without valid layout and shader bytecodes."
                    });
                }
                return false;
            }

            auto& cache = RHI::RHIPipelineCache::Get();
            RHI::RHIComputePipelineDesc spawnDesc{};
            spawnDesc.Layout = const_cast<RHI::RHIPipelineLayout*>(computeLayout);
            spawnDesc.ComputeShader = result.SpawnCS;
            gen->SpawnPipeline = cache.GetOrCreateComputePipeline(spawnDesc);

            RHI::RHIComputePipelineDesc updateDesc{};
            updateDesc.Layout = const_cast<RHI::RHIPipelineLayout*>(computeLayout);
            updateDesc.ComputeShader = result.UpdateAndCompactCS;
            gen->UpdateAndCompactPipeline = cache.GetOrCreateComputePipeline(updateDesc);

            if (!gen->SpawnPipeline || !gen->UpdateAndCompactPipeline) {
                if (outDiagnostics) {
                    outDiagnostics->push_back({
                        VFXDiagnosticSeverity::Error,
                        result.SemanticRevision,
                        result.EmitterId,
                        "",
                        "",
                        "VFX_COMPILE_PSO_CREATE_FAILED",
                        "RHIPipelineCache failed to create native compute PSO for custom VFX shader."
                    });
                }
                return false;
            }
        }

        outGeneration = std::move(gen);
        return true;
    }

    bool VFXGenerationStore::AcceptResult(const VFXCompileResult& result,
                                          uint64_t activeDeviceEpoch,
                                          const RHI::RHIPipelineLayout* computeLayout,
                                          const VFXCompileQueue* queue) {
        if (result.DeviceEpoch != activeDeviceEpoch) {
            ++m_StaleEpochDiscards;
            return false;
        }
        if (queue && result.SessionID != 0ull && queue->IsSessionCancelled(result.SessionID)) {
            ++m_OutOfOrderDiscards;
            return false;
        }

        const StreamKey sk{result.AssetUUID, result.EmitterId};
        Entry& entry = m_Entries[sk];

        if (result.SemanticRevision < entry.HighestAcceptedOrFailedRevision) {
            ++m_OutOfOrderDiscards;
            return false;
        }
        entry.HighestAcceptedOrFailedRevision = result.SemanticRevision;

        std::shared_ptr<const VFXReadyGeneration> nextGen;
        std::vector<VFXGraphDiagnostic> finalDiags;
        if (!VFXCompileQueue::FinalizeGeneration(result, activeDeviceEpoch, computeLayout, nextGen, &finalDiags)) {
            // Preserve entry.ActiveGeneration untouched! (valid -> invalid -> valid zero-blanking guarantee)
            entry.LatestDiagnostics = !finalDiags.empty() ? std::move(finalDiags) : result.Diagnostics;
            return false;
        }

        entry.ActiveGeneration = std::move(nextGen);
        entry.LatestDiagnostics.clear();
        return true;
    }

    void VFXGenerationStore::OnDeviceEpochChanged(uint64_t newEpoch) {
        for (auto& [key, entry] : m_Entries) {
            if (entry.ActiveGeneration && entry.ActiveGeneration->DeviceEpoch != newEpoch) {
                entry.ActiveGeneration.reset();
            }
        }
    }

    void VFXGenerationStore::RemoveEmitter(uint64_t assetUUID, const std::string& emitterId) {
        m_Entries.erase(StreamKey{assetUUID, emitterId});
    }

    void VFXGenerationStore::Clear() {
        m_Entries.clear();
    }

    std::shared_ptr<const VFXReadyGeneration> VFXGenerationStore::GetActiveGeneration(
        uint64_t assetUUID,
        const std::string& emitterId) const {
        const auto it = m_Entries.find(StreamKey{assetUUID, emitterId});
        return (it != m_Entries.end()) ? it->second.ActiveGeneration : nullptr;
    }

    const std::vector<VFXGraphDiagnostic>& VFXGenerationStore::GetLatestDiagnostics(
        uint64_t assetUUID,
        const std::string& emitterId) const {
        static const std::vector<VFXGraphDiagnostic> kEmpty;
        const auto it = m_Entries.find(StreamKey{assetUUID, emitterId});
        return (it != m_Entries.end()) ? it->second.LatestDiagnostics : kEmpty;
    }

} // namespace Kite
