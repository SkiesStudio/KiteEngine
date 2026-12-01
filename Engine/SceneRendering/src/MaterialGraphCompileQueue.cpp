#include <Kite/MaterialGraphCompileQueue.hpp>
#include <algorithm>
#include <iomanip>
#include <locale>
#include <sstream>

namespace Kite {
namespace {

    void AppendLengthField(std::ostringstream& out, std::string_view value) {
        out << value.size() << ':' << value << ';';
    }

    void AppendValue(std::ostringstream& out, const MaterialValue& value) {
        out << static_cast<unsigned>(value.Type) << '[';
        for (size_t i = 0; i < value.Components.size(); ++i) {
            if (i > 0) out << ',';
            out << std::setprecision(9) << value.Components[i];
        }
        out << ']';
    }

    void AppendPropertyValue(std::ostringstream& out, const MaterialNodePropertyValue& value) {
        if (const auto* s = std::get_if<std::string>(&value)) {
            out << 'S';
            AppendLengthField(out, *s);
        } else if (const auto* b = std::get_if<bool>(&value)) {
            out << (*b ? 'T' : 'F');
        } else if (const auto* mv = std::get_if<MaterialValue>(&value)) {
            out << 'V';
            AppendValue(out, *mv);
        }
    }

} // namespace

    MaterialGraphCompileQueue::MaterialGraphCompileQueue() = default;

    MaterialGraphCompileQueue::~MaterialGraphCompileQueue() {
        Shutdown();
    }

    uint64_t MaterialGraphCompileQueue::Enqueue(MaterialGraphCompileRequest request) {
        std::scoped_lock lock(m_Mutex);
        if (m_Stop) {
            return 0;
        }
        if (m_Pending.has_value()) {
            m_DiscardedStaleCount.fetch_add(1, std::memory_order_relaxed);
        }
        const uint64_t jobID = ++m_NextJobID;
        m_LatestJobID.store(jobID, std::memory_order_release);
        m_Pending = PendingJob{jobID, std::move(request)};
        if (!m_Worker.joinable()) {
            m_Worker = std::thread(&MaterialGraphCompileQueue::WorkerLoop, this);
        }
        m_WorkCV.notify_one();
        return jobID;
    }

    void MaterialGraphCompileQueue::CancelAll() {
        std::scoped_lock lock(m_Mutex);
        if (m_Pending.has_value()) {
            m_DiscardedStaleCount.fetch_add(1, std::memory_order_relaxed);
            m_Pending.reset();
        }
        // Advance latest ID so any currently executing worker job or unpolled result is recognized as stale.
        m_LatestJobID.store(++m_NextJobID, std::memory_order_release);
        m_Completed.clear();
    }

    void MaterialGraphCompileQueue::Shutdown() {
        std::thread workerToJoin;
        {
            std::scoped_lock lock(m_Mutex);
            if (m_Pending.has_value()) {
                m_DiscardedStaleCount.fetch_add(1, std::memory_order_relaxed);
                m_Pending.reset();
            }
            m_LatestJobID.store(++m_NextJobID, std::memory_order_release);
            m_Stop = true;
            m_Completed.clear();
            workerToJoin = std::move(m_Worker);
            m_WorkCV.notify_all();
        }
        if (workerToJoin.joinable()) {
            workerToJoin.join();
        }
    }

    bool MaterialGraphCompileQueue::PollCompleted(std::vector<MaterialGraphCompileResult>& outResults) {
        outResults.clear();
        std::scoped_lock lock(m_Mutex);
        if (m_Completed.empty()) {
            return false;
        }
        outResults.swap(m_Completed);
        return true;
    }

    void MaterialGraphCompileQueue::WaitForIdle() {
        std::unique_lock lock(m_Mutex);
        m_IdleCV.wait(lock, [&] { return m_Stop || (!m_Pending.has_value() && !m_WorkerActive); });
    }

    bool MaterialGraphCompileQueue::HasPendingWork() const {
        std::scoped_lock lock(m_Mutex);
        return m_Pending.has_value() || m_WorkerActive || !m_Completed.empty();
    }

    void MaterialGraphCompileQueue::WorkerLoop() {
        while (true) {
            PendingJob job;
            {
                std::unique_lock lock(m_Mutex);
                m_WorkCV.wait(lock, [&] { return m_Stop || m_Pending.has_value(); });
                if (m_Stop) {
                    m_WorkerActive = false;
                    m_IdleCV.notify_all();
                    return;
                }
                job = std::move(*m_Pending);
                m_Pending.reset();
                m_WorkerActive = true;
                m_ActiveJobID.store(job.JobID, std::memory_order_release);
            }

            std::optional<MaterialGraphCompileResult> result = ExecuteJob(job);

            {
                std::scoped_lock lock(m_Mutex);
                m_ActiveJobID.store(0, std::memory_order_release);
                if (!m_Stop) {
                    if (!result.has_value() || job.JobID != m_LatestJobID.load(std::memory_order_acquire)) {
                        m_DiscardedStaleCount.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        m_Completed.push_back(std::move(*result));
                    }
                }
                m_WorkerActive = false;
                m_IdleCV.notify_all();
            }
        }
    }

    std::optional<MaterialGraphCompileResult> MaterialGraphCompileQueue::ExecuteJob(const PendingJob& job) {
        auto isSuperseded = [&]() {
            return job.JobID != m_LatestJobID.load(std::memory_order_acquire);
        };
        if (isSuperseded()) {
            return std::nullopt;
        }

        MaterialGraphCompileResult out;
        out.JobID = job.JobID;
        out.WorkingRevision = job.Request.WorkingRevision;
        out.DeviceEpoch = job.Request.DeviceEpoch;
        out.DocumentIdentity = job.Request.Document.Identity;
        out.Target = job.Request.Target;

        const auto& req = job.Request;
        MaterialGraphDiagnostic diag;
        CompiledMaterialGraphProgram candidate;

        if (!MaterialGraphProgram::Prepare(req.Document, req.Target.Format, candidate, &diag,
                                           req.NodeRegistry, req.HLSLRegistry,
                                           req.Target.Compiler, req.Target.Backend)) {
            out.Error = std::move(diag);
            return out;
        }
        if (isSuperseded()) {
            return std::nullopt;
        }

        if (!MaterialGraphProgram::CompilePrepared(req.Document, candidate, &diag)) {
            out.Error = std::move(diag);
            return out;
        }
        if (isSuperseded()) {
            return std::nullopt;
        }

        if (!MaterialGraphProgram::Finalize(candidate, &diag)) {
            out.Error = std::move(diag);
            return out;
        }
        if (isSuperseded()) {
            return std::nullopt;
        }

        if (req.ResolveResources) {
            std::vector<std::string> symbols;
            symbols.reserve(candidate.BindingPlan.Textures.size());
            for (const auto& texture : candidate.BindingPlan.Textures) {
                symbols.push_back(texture.ResourceName);
            }
            const std::span<const std::string> live(symbols);
            if (!MaterialGraphResources::Resolve(req.Document, candidate.Graph, out.Resources, &diag, &live)) {
                out.Error = std::move(diag);
                return out;
            }
        }

        for (const auto& w : candidate.Graph.Warnings) {
            out.Warnings.push_back(w);
        }
        for (const auto& w : out.Resources.Warnings) {
            out.Warnings.push_back(w);
        }
        out.Program = std::move(candidate);
        out.Success = true;
        return out;
    }

    std::string MaterialGraphCompileQueue::ComputeSemanticFingerprint(const MaterialGraphDocument& document) {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << document.Identity << '|' << document.SchemaVersion << '|';
        AppendLengthField(out, document.Name);
        AppendLengthField(out, document.ShadingModel);
        AppendLengthField(out, document.SurfaceType);
        AppendLengthField(out, document.CullMode);
        out << (document.DepthWrite ? '1' : '0') << '\n';

        for (const auto& param : document.Parameters) {
            out << 'P';
            AppendLengthField(out, param.Name);
            AppendValue(out, param.Default);
            out << '\n';
        }
        for (const auto& node : document.Nodes) {
            out << 'N' << node.ID << ':';
            AppendLengthField(out, node.Type);
            for (const auto& attr : node.Attributes) {
                out << 'A';
                AppendLengthField(out, attr.Name);
                AppendPropertyValue(out, attr.Value);
            }
            for (const auto& prop : node.Properties) {
                out << 'R';
                AppendLengthField(out, prop.Name);
                AppendPropertyValue(out, prop.Value);
            }
            for (const auto& in : node.Inputs) {
                out << 'I';
                AppendLengthField(out, in.Name);
                out << static_cast<unsigned>(in.Type);
                if (in.Default) {
                    out << '=';
                    AppendValue(out, *in.Default);
                }
            }
            for (const auto& output : node.Outputs) {
                out << 'O';
                AppendLengthField(out, output.Name);
                out << static_cast<unsigned>(output.Type);
            }
            out << '\n';
        }
        for (const auto& conn : document.Connections) {
            out << 'C' << conn.From.NodeID << '.';
            AppendLengthField(out, conn.From.Pin);
            out << "->" << conn.To.NodeID << '.';
            AppendLengthField(out, conn.To.Pin);
            out << '\n';
        }
        return out.str();
    }

    bool MaterialGraphCompileQueue::FinalizeGeneration(
        const MaterialGraphDocument& document,
        const MaterialGraphCompileResult& result,
        const MaterialGraphReadyGeneration* previousCompatible,
        std::shared_ptr<const MaterialGraphReadyGeneration>& outGeneration,
        MaterialGraphDiagnostic* outError) {
        if (outError) *outError = {};
        if (!result.Success) {
            if (outError) *outError = result.Error;
            return false;
        }
        auto candidate = std::make_shared<MaterialGraphReadyGeneration>();
        candidate->ID = CustomProgramCache::AllocateGenerationID();
        candidate->DeviceEpoch = result.DeviceEpoch;
        candidate->Target = result.Target;
        candidate->Program = result.Program;
        candidate->Resources = result.Resources;
        candidate->PipelineKey = MaterialGraphRuntime::BuildPipelineKey(candidate->Program, candidate->Target);
        if (candidate->Target.Native) {
            if (!MaterialGraphRuntime::FinalizeNativeGeneration(
                    document, *candidate, previousCompatible, false, outError, nullptr)) {
                return false;
            }
        }
        outGeneration = std::move(candidate);
        return true;
    }

} // namespace Kite
