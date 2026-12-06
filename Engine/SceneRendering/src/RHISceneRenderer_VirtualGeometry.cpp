#include <Kite/RHISceneRenderer.hpp>
#include "RHISceneRendererPasses.hpp"
#include "Passes/PassShaderUtils.hpp"

#include <Kite/GPUInstanceStream.hpp>
#include <Kite/Log.hpp>
#include <Kite/VirtualGeometryPage.hpp>
#include <Kite/VirtualGeometryStreamer.hpp>

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace Kite {

    namespace {

        bool EndsWithCaseInsensitive(std::string_view value, std::string_view suffix) {
            if (value.size() < suffix.size()) {
                return false;
            }
            const size_t offset = value.size() - suffix.size();
            for (size_t i = 0u; i < suffix.size(); ++i) {
                const unsigned char a = static_cast<unsigned char>(value[offset + i]);
                const unsigned char b = static_cast<unsigned char>(suffix[i]);
                if (std::tolower(a) != std::tolower(b)) {
                    return false;
                }
            }
            return true;
        }

        VirtualGeometryStreamerDesc MakeDefaultVGStreamerDesc(uint32_t budgetMB, uint32_t maxUploadsPerFrame) {
            const uint64_t clampedMB = static_cast<uint64_t>(std::clamp(budgetMB, 16u, 2048u));
            const uint64_t budgetBytes = (std::max)(
                clampedMB * 1024ull * 1024ull,
                static_cast<uint64_t>(kVGPhysicalSlotBytes) * 64ull);

            VirtualGeometryStreamerDesc desc{};
            desc.PoolDesc.PoolBudgetBytes = budgetBytes;
            desc.PoolDesc.SlotSizeBytes = kVGPhysicalSlotBytes;
            desc.PoolDesc.DebugName = "SceneVGPagePool";
            desc.MaxPageUploadsPerFrame = std::clamp(maxUploadsPerFrame, 1u, 128u);
            desc.UseAsyncCopyQueue = false; // Recorded synchronously inside VGUpdatePass
            desc.DebugName = "SceneVGStreamer";
            return desc;
        }

        class VirtualGeometryUpdatePass final : public IRenderPass {
        public:
            const char* GetName() const override { return "VGUpdate"; }

            void UpdateFrame(VirtualGeometryStreamer* streamer, uint32_t frameIndex, bool active) {
                m_Streamer = streamer;
                m_FrameIndex = frameIndex;
                m_Active = active;
            }

            RenderPassResult Configure(const RenderPassContext&) override {
                if (!m_Active || !m_Streamer || !m_Streamer->IsValid()) {
                    return { RenderPassStatus::Disabled, "VGUpdate: streaming inactive" };
                }
                return {};
            }

            void Declare(RenderGraph& graph) override {
                if (!m_Active || !m_Streamer || !m_Streamer->IsValid()) {
                    return;
                }
                // Do not call MarkPassSideEffect(): RHISceneRenderer does not call MarkOutput(),
                // so enabling dead-pass culling drops every scene render pass in the graph.
                graph.AddPass(GetName(), {});
            }

            RenderPassResult Prepare(const RenderPassContext& context) override {
                if (!m_Active || !m_Streamer || !m_Streamer->IsValid() || !context.Graph) {
                    return RenderPassResult::Failed("VGUpdate: invalid state or graph");
                }
                if (!m_Streamer->PreparePendingFixupsForGraph()) {
                    return RenderPassResult::Failed("VGUpdate: PreparePendingFixupsForGraph failed");
                }
                m_Recorder.Reset(&context);
                auto declareBuf = [&](const RHI::RHIBuffer* buf, RHI::RHIAccess access, RenderGraph::Access mode) -> bool {
                    return buf && buf->IsValid() &&
                           context.Graph->DeclareBuffer(GetName(), buf->AcquireLease(), access, mode, true);
                };
                if (!declareBuf(m_Streamer->GetPageRequestHeaderBuffer(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write) ||
                    !declareBuf(m_Streamer->GetPageRequestRecordsBuffer(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write) ||
                    !declareBuf(m_Streamer->GetPageRequestHashKeysBuffer(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write) ||
                    !declareBuf(m_Streamer->GetPageRequestHashPrioritiesBuffer(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write) ||
                    !declareBuf(m_Streamer->GetPagePoolBuffer(), RHI::RHIAccess::CopyDest | RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Write) ||
                    !declareBuf(m_Streamer->GetPageTableBuffer(), RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Write) ||
                    !declareBuf(m_Streamer->GetGroupResidencyMaskBuffer(), RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Write) ||
                    !declareBuf(m_Streamer->GetActiveFixupCommandsBuffer(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read)) {
                    return RenderPassResult::Failed("VGUpdate: DeclareBuffer failed");
                }
                return {};
            }

            RenderPassResult Record(const RenderPassContext& context) override {
                if (!m_Active || !m_Streamer || !m_Streamer->IsValid() || !context.Commands) {
                    return RenderPassResult::Failed("VGUpdate: missing command buffer");
                }
                m_Recorder.SetContext(&context);
                if (!m_Recorder.BeginPass(GetName())) {
                    return RenderPassResult::Failed("VGUpdate: BeginPass failed");
                }
                auto& cmd = m_Recorder.Commands();
                if (!m_Streamer->RecordClearPageRequests(cmd, m_FrameIndex)) {
                    return RenderPassResult::Failed("VGUpdate: clear failed: " + m_Streamer->GetDiagnostic());
                }
                if (!m_Streamer->RecordPendingPageUploads(cmd)) {
                    return RenderPassResult::Failed("VGUpdate: uploads failed: " + m_Streamer->GetDiagnostic());
                }
                return {};
            }

            void Finalize(const RenderPassContext&, const RenderPassResult&) override {
                m_Recorder.Reset();
            }

        private:
            VirtualGeometryStreamer* m_Streamer = nullptr;
            uint32_t m_FrameIndex = 0u;
            bool m_Active = false;
            Passes::PassRecorder m_Recorder;
        };

        class VirtualGeometryFeedbackPass final : public IRenderPass {
        public:
            const char* GetName() const override { return "VGFeedback"; }

            void UpdateFrame(VirtualGeometryStreamer* streamer, uint32_t frameIndex, bool active) {
                m_Streamer = streamer;
                m_FrameIndex = frameIndex;
                m_Active = active;
            }

            RenderPassResult Configure(const RenderPassContext&) override {
                if (!m_Active || !m_Streamer || !m_Streamer->IsValid()) {
                    return { RenderPassStatus::Disabled, "VGFeedback: streaming inactive" };
                }
                return {};
            }

            void Declare(RenderGraph& graph) override {
                if (!m_Active || !m_Streamer || !m_Streamer->IsValid()) {
                    return;
                }
                // Do not call MarkPassSideEffect(): RHISceneRenderer does not call MarkOutput(),
                // so enabling dead-pass culling drops every scene render pass in the graph.
                graph.AddPass(GetName(), {});
            }

            RenderPassResult Prepare(const RenderPassContext& context) override {
                if (!m_Active || !m_Streamer || !m_Streamer->IsValid() || !context.Graph) {
                    return RenderPassResult::Failed("VGFeedback: invalid state or graph");
                }
                m_Recorder.Reset(&context);
                auto declareBuf = [&](const RHI::RHIBuffer* buf, RHI::RHIAccess access, RenderGraph::Access mode, bool defined) -> bool {
                    return buf && buf->IsValid() &&
                           context.Graph->DeclareBuffer(GetName(), buf->AcquireLease(), access, mode, defined);
                };
                if (!declareBuf(m_Streamer->GetPageRequestHeaderBuffer(), RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopySource, RenderGraph::Access::ReadWrite, true) ||
                    !declareBuf(m_Streamer->GetPageRequestRecordsBuffer(), RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopySource, RenderGraph::Access::ReadWrite, true) ||
                    !declareBuf(m_Streamer->GetPageRequestHashKeysBuffer(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true) ||
                    !declareBuf(m_Streamer->GetPageRequestHashPrioritiesBuffer(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true) ||
                    !declareBuf(m_Streamer->GetActiveReadbackBuffer(), RHI::RHIAccess::CopyDest, RenderGraph::Access::Write, false)) {
                    return RenderPassResult::Failed("VGFeedback: DeclareBuffer failed");
                }
                return {};
            }

            RenderPassResult Record(const RenderPassContext& context) override {
                if (!m_Active || !m_Streamer || !m_Streamer->IsValid() || !context.Commands) {
                    return RenderPassResult::Failed("VGFeedback: missing command buffer");
                }
                m_Recorder.SetContext(&context);
                if (!m_Recorder.BeginPass(GetName())) {
                    return RenderPassResult::Failed("VGFeedback: BeginPass failed");
                }
                auto& cmd = m_Recorder.Commands();
                if (!m_Streamer->RecordCompactAndReadbackPageRequests(cmd, m_FrameIndex)) {
                    return RenderPassResult::Failed("VGFeedback: readback record failed: " + m_Streamer->GetDiagnostic());
                }
                return {};
            }

            void Finalize(const RenderPassContext&, const RenderPassResult&) override {
                m_Recorder.Reset();
            }

        private:
            VirtualGeometryStreamer* m_Streamer = nullptr;
            uint32_t m_FrameIndex = 0u;
            bool m_Active = false;
            Passes::PassRecorder m_Recorder;
        };

    } // namespace

    bool RHISceneRenderer::RegisterVirtualGeometryAsset(const std::filesystem::path& kitebinPath,
                                                        uint32_t& outAssetID,
                                                        std::string* outError) {
        outAssetID = 0u;
        if (!m_Device || !m_Device->IsInitialized()) {
            if (outError) *outError = "RHISceneRenderer device not initialized.";
            return false;
        }
        if (!m_VirtualGeometryStreamer) {
            auto streamer = std::make_unique<VirtualGeometryStreamer>();
            if (!streamer->Init(MakeDefaultVGStreamerDesc(256u, 16u))) {
                if (outError) *outError = streamer->GetDiagnostic();
                return false;
            }
            m_VirtualGeometryStreamer = std::move(streamer);
        }
        if (!m_VGUpdatePass) {
            m_VGUpdatePass = std::make_unique<VirtualGeometryUpdatePass>();
        }
        if (!m_VGFeedbackPass) {
            m_VGFeedbackPass = std::make_unique<VirtualGeometryFeedbackPass>();
        }
        return m_VirtualGeometryStreamer->RegisterStreamingAsset(kitebinPath, outAssetID, outError);
    }

    void RHISceneRenderer::ResetVirtualGeometryStreaming() {
        m_VGUpdatePass.reset();
        m_VGFeedbackPass.reset();
        m_VPAGPathCache.clear();
        m_InMemoryVPAGCache.clear();
        if (m_VirtualGeometryStreamer) {
            m_VirtualGeometryStreamer->Shutdown();
            m_VirtualGeometryStreamer.reset();
        }
        m_VGFrameCounter = 0u;
    }

    void RHISceneRenderer::SyncVirtualGeometryStreaming(FrameRecordState& s) {
        s.fs.VGBindings = {};
        s.fs.VGStreamer = nullptr;

        auto deactivatePasses = [&]() {
            if (m_VGUpdatePass) {
                static_cast<VirtualGeometryUpdatePass*>(m_VGUpdatePass.get())->UpdateFrame(nullptr, m_VGFrameCounter, false);
            }
            if (m_VGFeedbackPass) {
                static_cast<VirtualGeometryFeedbackPass*>(m_VGFeedbackPass.get())->UpdateFrame(nullptr, m_VGFrameCounter, false);
            }
        };

        const auto& settings = s.viewCtx.GetInput().Settings;
        if (!settings.EnableVirtualGeometryStreaming || !s.instanceSlice.Valid) {
            deactivatePasses();
            return;
        }

        const auto& world = s.inputs.world;
        std::vector<uint32_t> meshAssetIDs(world.MeshTable.size(), 0u);
        for (size_t mi = 0u; mi < world.MeshTable.size(); ++mi) {
            const auto& rec = world.MeshTable[mi];
            if (rec.InMemoryVPAG && !rec.InMemoryVPAG->Empty() && rec.ProceduralAssetKey != 0ull) {
                auto cachedMem = m_InMemoryVPAGCache.find(rec.ProceduralAssetKey);
                if (cachedMem != m_InMemoryVPAGCache.end() &&
                    cachedMem->second.Revision == rec.ProceduralContentRevision &&
                    cachedMem->second.AssetID != 0u) {
                    meshAssetIDs[mi] = cachedMem->second.AssetID;
                    continue;
                }
                if (!m_VirtualGeometryStreamer) {
                    auto streamer = std::make_unique<VirtualGeometryStreamer>();
                    if (!streamer->Init(MakeDefaultVGStreamerDesc(
                            settings.VirtualGeometryPoolBudgetMB,
                            settings.VirtualGeometryMaxPageUploadsPerFrame))) {
                        KITE_CORE_WARN("RHISceneRenderer: VirtualGeometryStreamer init failed: {0}", streamer->GetDiagnostic());
                        continue;
                    }
                    m_VirtualGeometryStreamer = std::move(streamer);
                }
                if (cachedMem != m_InMemoryVPAGCache.end() && cachedMem->second.AssetID != 0u) {
                    m_VirtualGeometryStreamer->UnregisterStreamingAsset(cachedMem->second.AssetID);
                }
                uint32_t registeredID = 0u;
                std::string regErr;
                if (m_VirtualGeometryStreamer->RegisterInMemoryStreamingAsset(rec.InMemoryVPAG, registeredID, &regErr) &&
                    registeredID != 0u) {
                    m_InMemoryVPAGCache[rec.ProceduralAssetKey] = { rec.ProceduralContentRevision, registeredID };
                    meshAssetIDs[mi] = registeredID;
                } else {
                    KITE_CORE_WARN("RHISceneRenderer: RegisterInMemoryStreamingAsset failed: {0}", regErr);
                }
                continue;
            }
            const std::string candidate = !rec.StreamingKitebinPath.empty()
                ? rec.StreamingKitebinPath
                : (EndsWithCaseInsensitive(rec.MeshURI, ".kitebin") ? rec.MeshURI : std::string{});
            if (candidate.empty()) {
                continue;
            }
            auto cachedIt = m_VPAGPathCache.find(candidate);
            if (cachedIt != m_VPAGPathCache.end()) {
                meshAssetIDs[mi] = cachedIt->second;
                continue;
            }

            if (!m_VirtualGeometryStreamer) {
                VirtualGeometryOpenedStream probeStream{};
                if (!VirtualGeometryPageBuilder::OpenStreamFromFile(candidate, probeStream)) {
                    m_VPAGPathCache.emplace(candidate, 0u);
                    continue;
                }
                auto streamer = std::make_unique<VirtualGeometryStreamer>();
                if (!streamer->Init(MakeDefaultVGStreamerDesc(
                        settings.VirtualGeometryPoolBudgetMB,
                        settings.VirtualGeometryMaxPageUploadsPerFrame))) {
                    KITE_CORE_WARN("RHISceneRenderer: VirtualGeometryStreamer init failed: {0}", streamer->GetDiagnostic());
                    m_VPAGPathCache.emplace(candidate, 0u);
                    continue;
                }
                m_VirtualGeometryStreamer = std::move(streamer);
            }

            uint32_t registeredID = 0u;
            std::string regErr;
            if (RegisterVirtualGeometryAsset(candidate, registeredID, &regErr) && registeredID != 0u) {
                m_VPAGPathCache.emplace(candidate, registeredID);
                meshAssetIDs[mi] = registeredID;
            } else {
                m_VPAGPathCache.emplace(candidate, 0u);
            }
        }

        std::vector<uint32_t> batchAssetIDs(world.InstancedBatches.size(), 0u);
        for (size_t bi = 0u; bi < world.InstancedBatches.size(); ++bi) {
            const auto& batch = world.InstancedBatches[bi];
            if (!batch.Visible || !batch.EnableNanite) continue;
            const std::string candidate = !batch.StreamingKitebinPath.empty()
                ? batch.StreamingKitebinPath
                : (EndsWithCaseInsensitive(batch.MeshPaths[0], ".kitebin") ? batch.MeshPaths[0] : std::string{});
            if (candidate.empty()) continue;
            if (const auto cachedIt = m_VPAGPathCache.find(candidate); cachedIt != m_VPAGPathCache.end()) {
                batchAssetIDs[bi] = cachedIt->second;
                continue;
            }
            if (!m_VirtualGeometryStreamer) {
                VirtualGeometryOpenedStream probeStream{};
                if (!VirtualGeometryPageBuilder::OpenStreamFromFile(candidate, probeStream)) {
                    m_VPAGPathCache.emplace(candidate, 0u);
                    continue;
                }
                auto streamer = std::make_unique<VirtualGeometryStreamer>();
                if (!streamer->Init(MakeDefaultVGStreamerDesc(
                        settings.VirtualGeometryPoolBudgetMB,
                        settings.VirtualGeometryMaxPageUploadsPerFrame))) {
                    KITE_CORE_WARN("RHISceneRenderer: VirtualGeometryStreamer init failed: {0}", streamer->GetDiagnostic());
                    m_VPAGPathCache.emplace(candidate, 0u);
                    continue;
                }
                m_VirtualGeometryStreamer = std::move(streamer);
            }
            uint32_t registeredID = 0u;
            std::string regErr;
            if (RegisterVirtualGeometryAsset(candidate, registeredID, &regErr) && registeredID != 0u) {
                m_VPAGPathCache.emplace(candidate, registeredID);
                batchAssetIDs[bi] = registeredID;
            } else {
                m_VPAGPathCache.emplace(candidate, 0u);
            }
        }

        if (!m_VirtualGeometryStreamer || !m_VirtualGeometryStreamer->IsValid() ||
            m_VirtualGeometryStreamer->GetStats().RegisteredAssetCount == 0u) {
            deactivatePasses();
            return;
        }

        if (!m_VGUpdatePass) {
            m_VGUpdatePass = std::make_unique<VirtualGeometryUpdatePass>();
        }
        if (!m_VGFeedbackPass) {
            m_VGFeedbackPass = std::make_unique<VirtualGeometryFeedbackPass>();
        }

        m_VirtualGeometryStreamer->EnsureDeviceEpoch();
        m_VirtualGeometryStreamer->PollAndDispatchPageLoads();

        const uint32_t instCount = s.instanceSlice.InstanceCount;
        std::vector<GPUInstanceStreamingDesc> descs(instCount);
        std::vector<uint8_t> hasVPAG(instCount, 0u);

        const size_t meshInstCount = std::min(
            world.Meshes.size(),
            s.instanceSlice.WorldMeshToInstanceIndex.size());
        for (size_t i = 0u; i < meshInstCount; ++i) {
            const uint32_t gpuIdx = s.instanceSlice.WorldMeshToInstanceIndex[i];
            if (gpuIdx >= instCount) {
                continue;
            }
            const uint32_t meshIdx = world.Meshes[i].MeshIndex;
            if (meshIdx >= meshAssetIDs.size()) {
                continue;
            }
            const uint32_t assetID = meshAssetIDs[meshIdx];
            if (assetID == 0u) {
                continue;
            }
            GPUInstanceStreamingDesc desc{};
            if (m_VirtualGeometryStreamer->GetAssetStreamingDesc(assetID, desc)) {
                descs[gpuIdx] = desc;
                hasVPAG[gpuIdx] = 1u;
            }
        }

        const auto& batchRanges = s.instanceSlice.WorldInstancedBatchRanges;
        for (size_t bi = 0u; bi < batchAssetIDs.size() && bi < batchRanges.size(); ++bi) {
            const uint32_t assetID = batchAssetIDs[bi];
            const auto& range = batchRanges[bi];
            if (assetID == 0u || range.InstanceCount == 0u || range.FirstInstance >= instCount) {
                continue;
            }
            GPUInstanceStreamingDesc desc{};
            if (m_VirtualGeometryStreamer->GetAssetStreamingDesc(assetID, desc)) {
                const uint32_t endInst = std::min(instCount, range.FirstInstance + range.InstanceCount);
                for (uint32_t gpuIdx = range.FirstInstance; gpuIdx < endInst; ++gpuIdx) {
                    descs[gpuIdx] = desc;
                    hasVPAG[gpuIdx] = 1u;
                }
            }
        }

        m_VirtualGeometryStreamer->UploadInstanceStreamingTable(descs);
        if (m_InstanceStream && instCount > 0u) {
            m_InstanceStream->PatchStreamingFlags(s.instanceSlice, hasVPAG);
        }

        s.fs.VGBindings = m_VirtualGeometryStreamer->GetSceneBindings();
        s.fs.VGStreamer = m_VirtualGeometryStreamer.get();
        const uint32_t vgFrame = ++m_VGFrameCounter;
        const bool active = s.fs.VGBindings.Active;
        static_cast<VirtualGeometryUpdatePass*>(m_VGUpdatePass.get())->UpdateFrame(
            m_VirtualGeometryStreamer.get(), vgFrame, active);
        static_cast<VirtualGeometryFeedbackPass*>(m_VGFeedbackPass.get())->UpdateFrame(
            m_VirtualGeometryStreamer.get(), vgFrame, active);
    }

} // namespace Kite
