#include "TerrainDeformationPass.hpp"

#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace Kite::Passes {
    using namespace RHI;

    namespace {
        uint32_t CountComputeRootDwords(const nri::PipelineLayoutDesc& desc) {
            uint32_t dwords = desc.rootDescriptorNum * 2u;
            for (uint32_t i = 0u; i < desc.descriptorSetNum; ++i) {
                bool hasRes = false;
                bool hasSamp = false;
                for (uint32_t r = 0u; r < desc.descriptorSets[i].rangeNum; ++r) {
                    if (desc.descriptorSets[i].ranges[r].descriptorType == nri::DescriptorType::SAMPLER) {
                        hasSamp = true;
                    } else {
                        hasRes = true;
                    }
                }
                if (hasRes) ++dwords;
                if (hasSamp) ++dwords;
            }
            return dwords;
        }

        inline uint64_t MixHash(uint64_t h, uint64_t v) noexcept {
            h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            return h;
        }

        uint32_t FloatToU32Bits(float f) noexcept {
            uint32_t u = 0u;
            std::memcpy(&u, &f, sizeof(u));
            return u;
        }

        uint64_t HashTerrainDeformStamp(const RenderTerrainDeformStamp& td) noexcept {
            uint64_t h = 14695981039346656037ull;
            h = MixHash(h, td.OwnerId);
            h = MixHash(h, td.StampId);
            // Quantize coordinates at millimeter scale so ViewOriginD re-bases keep consistent identity if unmodified,
            // while moved wheel segments (PrevPosition -> Position) generate distinct hashes.
            auto qmm = [](float v) -> uint64_t {
                return static_cast<uint64_t>(static_cast<int64_t>(std::llround(static_cast<double>(v) * 100.0)));
            };
            h = MixHash(h, qmm(td.RadiusMeters));
            h = MixHash(h, qmm(td.DepthDeltaMeters));
            h = MixHash(h, qmm(td.RimHeightMeters));
            h = MixHash(h, qmm(td.ScorchOrMudFactor));
            h = MixHash(h, static_cast<uint64_t>(td.Kind));
            h = MixHash(h, qmm(td.PrevPosition.x - td.Position.x));
            h = MixHash(h, qmm(td.PrevPosition.z - td.Position.z));
            return h;
        }

        uint64_t ComputeStampKey(const RenderTerrainDeformStamp& td, const glm::dvec3& viewOriginD) noexcept {
            if (td.StampId != 0ull) {
                return MixHash(td.OwnerId, td.StampId);
            }
            const int64_t wx = static_cast<int64_t>(std::llround((static_cast<double>(td.Position.x) + viewOriginD.x) * 20.0));
            const int64_t wz = static_cast<int64_t>(std::llround((static_cast<double>(td.Position.z) + viewOriginD.z) * 20.0));
            uint64_t k = MixHash(td.OwnerId, static_cast<uint64_t>(wx));
            k = MixHash(k, static_cast<uint64_t>(wz));
            return MixHash(k, static_cast<uint64_t>(td.Kind));
        }

        constexpr uint32_t kStampFlagPersistDelta = (1u << 1u);
        constexpr uint32_t kGPUFlagReprojectNewlyScrolledOnly = 16u;
    } // namespace

    bool TerrainDeformationPass::Init(const RHIDevice& device) {
        Shutdown();
        if (!CompileShaders(device) || !CreatePipelineAndRings()) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void TerrainDeformationPass::Shutdown() {
        m_Recorder.Reset();
        m_PreparedCB = nullptr;
        m_PreparedStampBuf = nullptr;
        m_PreparedStamps.clear();
        m_ViewTargets.clear();
        m_DescRing.Shutdown();
        m_ConstantRing.Shutdown();
        m_StampRing.Shutdown();
        m_FallbackRG16FTex.Shutdown();
        m_Pipeline = nullptr;
        m_Layout.Shutdown();
        m_DeformCS = {};
        m_RootDwords = 0u;
        m_Initialized = false;
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::TerrainDeformGrid, 0ull);
    }

    bool TerrainDeformationPass::ReloadShaders(const RHIDevice& device) {
        return Init(device);
    }

    void TerrainDeformationPass::RetireView(uint64_t viewKey) {
        if (m_ViewTargets.erase(viewKey) > 0u) {
            UpdateMemoryTelemetry();
        }
    }

    bool TerrainDeformationPass::CompileShaders(const RHIDevice& device) {
        std::filesystem::path path;
        std::string src;
        if (!LoadSceneShaderSource("TerrainDeformCS.hlsl", path, src, "TerrainDeformationPass")) {
            return false;
        }
        return CompileSceneShaderEntry(device, src, path, "CSDeformTerrainGrid", RHIShaderStage::Compute,
                                       m_DeformCS, "TerrainDeformationPass CS");
    }

    bool TerrainDeformationPass::CreatePipelineAndRings() {
        const nri::StageBits csStage = nri::StageBits::COMPUTE_SHADER;
        const nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, csStage };
        std::array<nri::DescriptorRangeDesc, 3> s1Ranges{};
        s1Ranges[0] = { 0u, 1u, nri::DescriptorType::TEXTURE, csStage, nri::DescriptorRangeBits::NONE };
        s1Ranges[1] = { 1u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, csStage, nri::DescriptorRangeBits::NONE };
        s1Ranges[2] = { 2u, 1u, nri::DescriptorType::STORAGE_TEXTURE, csStage, nri::DescriptorRangeBits::NONE };

        const nri::DescriptorSetDesc s1Set{ 1u, s1Ranges.data(), static_cast<uint32_t>(s1Ranges.size()), nri::DescriptorSetBits::NONE };
        nri::PipelineLayoutDesc pl{};
        pl.rootRegisterSpace = 0u;
        pl.rootDescriptors = &rootCB;
        pl.rootDescriptorNum = 1u;
        pl.descriptorSets = &s1Set;
        pl.descriptorSetNum = 1u;
        pl.shaderStages = csStage;

        m_RootDwords = CountComputeRootDwords(pl);
        if (m_RootDwords > 64u || !m_Layout.Init(pl)) {
            KITE_CORE_ERROR("TerrainDeformationPass: compute layout invalid (dwords={})", m_RootDwords);
            return false;
        }

        RHIComputePipelineDesc cpDesc{};
        cpDesc.Layout = &m_Layout;
        cpDesc.ComputeShader = m_DeformCS;
        m_Pipeline = RHIPipelineCache::Get().GetOrCreateComputePipeline(cpDesc);
        if (!m_Pipeline) {
            KITE_CORE_ERROR("TerrainDeformationPass: failed creating compute pipeline");
            return false;
        }

        RHIDescriptorRingDesc descRing{};
        descRing.PoolDesc.MaxDescriptorSets = 8u;
        descRing.PoolDesc.MaxTextures = 8u;
        descRing.PoolDesc.MaxStructuredBuffers = 8u;
        descRing.PoolDesc.MaxStorageTextures = 8u;
        descRing.MinSlots = 3u;
        descRing.MaxSlots = 8u;
        if (!m_DescRing.Init(descRing, [this](RHIDescriptorPool& pool, std::vector<nri::DescriptorSet*>& outSets) {
                auto* s1 = pool.AllocateDescriptorSet(m_Layout, 0u);
                if (!s1) return false;
                outSets.push_back(s1);
                return true;
            })) {
            return false;
        }

        RHIBufferRingDesc cbDesc{};
        cbDesc.BufferDesc = RHIBufferDesc::Constant(sizeof(RHITerrainDeformConstants), RHIMemoryLocation::HostUpload, "TerrainDeformCBuf");
        cbDesc.MinSlots = 3u;
        cbDesc.MaxSlots = 8u;
        if (!m_ConstantRing.Init(cbDesc)) return false;

        RHIBufferRingDesc stampDesc{};
        stampDesc.BufferDesc = RHIBufferDesc::Structured(kMaxGPUStampsPerDispatch, sizeof(TerrainDeformStampGPU),
                                                         false, RHIMemoryLocation::HostUpload, "TerrainDeformStampRing");
        stampDesc.MinSlots = 3u;
        stampDesc.MaxSlots = 8u;
        if (!m_StampRing.Init(stampDesc)) return false;

        auto fbDesc = RHITextureDesc::StorageTexture2D(1u, 1u, RHITextureFormat::RG16_FLOAT, "TerrainDeformFallbackRG16F");
        fbDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage | RHITextureUsage::CopyDest;
        if (!m_FallbackRG16FTex.Init(fbDesc)) return false;
        const uint32_t zero32 = 0u;
        (void)m_FallbackRG16FTex.UploadRegion2D(0u, 0u, 0u, 1u, 1u, &zero32, 4u, 4u);

        return true;
    }

    TerrainDeformationFrameOutput TerrainDeformationPass::EnsureAndPrepareViewTargets(
        uint64_t viewKey,
        uint32_t resolution,
        const glm::dvec3& viewOriginD,
        const glm::vec3& cameraRelPos,
        double coverageMeters,
        bool cameraCut) {
        TerrainDeformationFrameOutput out{};
        if (!m_Initialized || !RHIDevice::Get().CanCreateResources()) {
            return out;
        }
        const uint32_t clampedRes = std::clamp(resolution != 0u ? resolution : kDefaultResolution, 128u, 2048u);
        const double clampedSpan = std::clamp(coverageMeters, 32.0, 1024.0);
        const double texelMeters = clampedSpan / static_cast<double>(clampedRes);
        const uint64_t epoch = RHIDevice::Get().GetEpoch();

        ViewTargetState& vt = m_ViewTargets[viewKey];
        const bool needCreate = (!vt.DeformGrid[0] || !vt.DeformGrid[1] || !vt.DeformGrid[0]->IsValid() ||
            !vt.DeformGrid[1]->IsValid() || vt.DeformGrid[0]->GetWidth() != clampedRes || vt.DeviceEpoch != epoch);
        if (needCreate) {
            for (uint32_t i = 0u; i < 2u; ++i) {
                vt.DeformGrid[i] = std::make_unique<RHITexture>();
                auto td = RHITextureDesc::StorageTexture2D(
                    clampedRes, clampedRes, RHITextureFormat::RG16_FLOAT,
                    i == 0u ? "TerrainDeformGridA" : "TerrainDeformGridB");
                td.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage;
                if (!vt.DeformGrid[i]->Init(td)) {
                    vt.DeformGrid[0].reset();
                    vt.DeformGrid[1].reset();
                    vt.HasInitializedGrid = false;
                    UpdateMemoryTelemetry();
                    return out;
                }
            }
            vt.WriteIndex = 0u;
            vt.HasInitializedGrid = false;
            vt.DeviceEpoch = epoch;
            vt.AppliedStampSignatures.clear();
            vt.AppliedStampOrder.clear();
        }

        const glm::dvec2 camAbsXZ(
            viewOriginD.x + static_cast<double>(cameraRelPos.x),
            viewOriginD.z + static_cast<double>(cameraRelPos.z));
        const glm::dvec2 snappedOriginD(
            std::floor((camAbsXZ.x - clampedSpan * 0.5) / texelMeters) * texelMeters,
            std::floor((camAbsXZ.y - clampedSpan * 0.5) / texelMeters) * texelMeters);

        const bool spanChanged = std::abs(vt.CoverageMeters - clampedSpan) > 1e-3;
        const bool firstInit = !vt.HasInitializedGrid;
        const bool resetGrid = firstInit || cameraCut || spanChanged;

        int32_t scrollDX = 0;
        int32_t scrollDZ = 0;
        const glm::dvec2 prevOriginD = vt.HasInitializedGrid ? vt.AbsOriginXZ : snappedOriginD;
        if (!resetGrid) {
            scrollDX = static_cast<int32_t>(std::llround((snappedOriginD.x - vt.AbsOriginXZ.x) / texelMeters));
            scrollDZ = static_cast<int32_t>(std::llround((snappedOriginD.y - vt.AbsOriginXZ.y) / texelMeters));
        }

        const bool fullShiftReset = !resetGrid &&
            (std::abs(scrollDX) >= static_cast<int32_t>(clampedRes) ||
             std::abs(scrollDZ) >= static_cast<int32_t>(clampedRes));
        const bool finalReset = resetGrid || fullShiftReset;
        if (finalReset) {
            vt.AppliedStampSignatures.clear();
            vt.AppliedStampOrder.clear();
            scrollDX = 0;
            scrollDZ = 0;
        }

        const uint32_t writeIdx = vt.WriteIndex & 1u;
        const uint32_t readIdx = writeIdx ^ 1u;
        vt.AbsOriginXZ = snappedOriginD;
        vt.CoverageMeters = clampedSpan;
        vt.HasInitializedGrid = true;
        vt.WriteIndex = writeIdx ^ 1u;

        out.DeformWriteTex = vt.DeformGrid[writeIdx].get();
        out.DeformPrevReadTex = vt.DeformGrid[readIdx].get();
        out.GridOriginRelXZ = glm::vec2(snappedOriginD - glm::dvec2(viewOriginD.x, viewOriginD.z));
        out.PrevGridOriginRelXZ = glm::vec2(prevOriginD - glm::dvec2(viewOriginD.x, viewOriginD.z));
        out.ScrollDeltaTexelsX = scrollDX;
        out.ScrollDeltaTexelsZ = scrollDZ;
        out.GridWorldSpan = static_cast<float>(clampedSpan);
        out.Resolution = clampedRes;
        out.HasPrevGrid = !firstInit && !finalReset;
        out.ResetGrid = finalReset;

        UpdateMemoryTelemetry();
        return out;
    }

    void TerrainDeformationPass::UpdateMemoryTelemetry() const {
        uint64_t bytes = 0ull;
        for (const auto& [vk, vt] : m_ViewTargets) {
            (void)vk;
            for (const auto& tex : vt.DeformGrid) {
                if (tex && tex->IsValid()) {
                    bytes += ComputeTextureSliceSizeBytes(RHITextureFormat::RG16_FLOAT, tex->GetWidth(), tex->GetHeight());
                }
            }
        }
        MemoryTelemetryRegistry::Get().SetGauge(MemoryDomain::TerrainDeformGrid, bytes);
    }

    void TerrainDeformationPass::SetFrameInputs(TerrainDeformationBinding binding) {
        m_Frame = std::move(binding);
    }

    void TerrainDeformationPass::ClearFrameInputs() noexcept {
        m_Frame.reset();
        m_PreparedCB = nullptr;
        m_PreparedStampBuf = nullptr;
        m_PreparedStamps.clear();
    }

    void TerrainDeformationPass::StampCompletion(RHICompletionToken completion) {
        if (!completion) return;
        m_DescRing.StampActiveCompletion(completion);
        m_ConstantRing.StampActive(completion);
        m_StampRing.StampActive(completion);
    }

    RenderPassResult TerrainDeformationPass::Configure(const RenderPassContext& context) {
        if (!m_Initialized) {
            return RenderPassResult::Failed("TerrainDeformationPass: GPU resources not initialized");
        }
        if (!m_Frame.has_value() || !m_Frame->Enabled || !context.Graph) {
            return { RenderPassStatus::Disabled, "TerrainDeformationPass: disabled" };
        }
        return {};
    }

    void TerrainDeformationPass::Declare(RenderGraph& graph) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) return;
        const auto& f = *m_Frame;
        using Layout = RHIResourceLayout;
        std::vector<RenderGraph::Use> uses;
        if (f.DeformReadRes != UINT32_MAX) {
            uses.push_back({ f.DeformReadRes, Layout::ShaderResource, RenderGraph::Access::Read });
        }
        if (f.DeformWriteRes != UINT32_MAX) {
            uses.push_back({ f.DeformWriteRes, Layout::ShaderResourceStorage, RenderGraph::Access::Write });
        }
        const auto queue = f.AllowAsyncCompute ? RenderGraph::PassQueue::AsyncCompute : RenderGraph::PassQueue::Graphics;
        graph.AddPass(GetName(), queue, std::move(uses));
    }

    std::vector<TerrainDeformStampGPU> TerrainDeformationPass::BuildPendingStampsForView(
        const TerrainDeformationBinding& f,
        ViewTargetState* viewState) {
        std::vector<TerrainDeformStampGPU> gpuStamps;
        if (!f.World || f.World->TerrainDeformStamps.empty()) {
            return gpuStamps;
        }
        const glm::dvec3 viewOriginD = f.World->HasViewOrigin ? f.World->ViewOriginD : glm::dvec3(0.0);
        const float gridMinX = f.GridOriginRelXZ.x;
        const float gridMinZ = f.GridOriginRelXZ.y;
        const float gridMaxX = gridMinX + f.GridWorldSpan;
        const float gridMaxZ = gridMinZ + f.GridWorldSpan;
        const bool hasScroll = !f.ResetGrid && (f.ScrollDeltaTexelsX != 0 || f.ScrollDeltaTexelsZ != 0);

        gpuStamps.reserve((std::min)(f.World->TerrainDeformStamps.size(), static_cast<size_t>(kMaxGPUStampsPerDispatch)));
        for (const auto& td : f.World->TerrainDeformStamps) {
            if (gpuStamps.size() >= kMaxGPUStampsPerDispatch) break;
            const float padRadius = (std::max)(td.RadiusMeters, 0.05f) * 1.7f;
            const float minX = (std::min)(td.Position.x, td.PrevPosition.x) - padRadius;
            const float maxX = (std::max)(td.Position.x, td.PrevPosition.x) + padRadius;
            const float minZ = (std::min)(td.Position.z, td.PrevPosition.z) - padRadius;
            const float maxZ = (std::max)(td.Position.z, td.PrevPosition.z) + padRadius;
            if (maxX < gridMinX || minX > gridMaxX || maxZ < gridMinZ || minZ > gridMaxZ) {
                continue;
            }

            const uint64_t stampKey = ComputeStampKey(td, viewOriginD);
            const uint64_t stampSig = HashTerrainDeformStamp(td);
            bool alreadyApplied = false;
            if (viewState) {
                if (const auto it = viewState->AppliedStampSignatures.find(stampKey);
                    it != viewState->AppliedStampSignatures.end() && it->second == stampSig) {
                    alreadyApplied = true;
                }
            }

            const bool isPersistent = (td.Flags & kStampFlagPersistDelta) != 0u;
            if (alreadyApplied && !(hasScroll && isPersistent)) {
                continue;
            }

            if (viewState && !alreadyApplied) {
                if (viewState->AppliedStampSignatures.find(stampKey) == viewState->AppliedStampSignatures.end()) {
                    if (viewState->AppliedStampOrder.size() >= kMaxStampCacheEntries) {
                        const uint64_t evictKey = viewState->AppliedStampOrder.front();
                        viewState->AppliedStampOrder.pop_front();
                        viewState->AppliedStampSignatures.erase(evictKey);
                    }
                    viewState->AppliedStampOrder.push_back(stampKey);
                }
                viewState->AppliedStampSignatures[stampKey] = stampSig;
            }

            TerrainDeformStampGPU gpu{};
            gpu.Position = td.Position;
            gpu.RadiusMeters = (std::max)(td.RadiusMeters, 0.05f);
            gpu.PrevPosition = td.PrevPosition;
            gpu.DepthDeltaMeters = td.DepthDeltaMeters;
            gpu.RimHeightMeters = td.RimHeightMeters;
            gpu.ScorchOrMudFactor = std::clamp(td.ScorchOrMudFactor, 0.0f, 1.0f);
            gpu.Kind = static_cast<uint32_t>(td.Kind);
            gpu.Flags = td.Flags | (alreadyApplied ? kGPUFlagReprojectNewlyScrolledOnly : 0u);
            gpuStamps.push_back(gpu);
        }
        return gpuStamps;
    }

    RenderPassResult TerrainDeformationPass::Prepare(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return {};
        }
        m_Recorder.Reset(&context);
        m_PreparedCB = nullptr;
        m_PreparedStampBuf = nullptr;
        m_PreparedStamps.clear();

        const auto& f = *m_Frame;
        if (!m_FallbackRG16FTex.IsValid() ||
            (m_FallbackRG16FTex.GetSRV() && !context.Graph->DeclareRead(GetName(), m_FallbackRG16FTex.GetSRV()))) {
            return RenderPassResult::Failed("TerrainDeformationPass: fallback SRV declare failed");
        }
        if (!f.PreparedTargets.DeformWriteTex || !f.PreparedTargets.DeformWriteTex->IsValid()) {
            return RenderPassResult::Failed("TerrainDeformationPass: invalid output DeformGrid target");
        }

        ViewTargetState* vtPtr = nullptr;
        if (const auto it = m_ViewTargets.find(f.ViewKey); it != m_ViewTargets.end()) {
            vtPtr = &it->second;
        }
        m_PreparedStamps = BuildPendingStampsForView(f, vtPtr);
        if (f.ActiveStampCountOut) {
            *f.ActiveStampCountOut = static_cast<uint32_t>(m_PreparedStamps.size());
        }

        m_PreparedCB = m_ConstantRing.AcquireIdle(sizeof(RHITerrainDeformConstants));
        m_PreparedStampBuf = m_StampRing.AcquireIdle(kMaxGPUStampsPerDispatch * sizeof(TerrainDeformStampGPU));
        if (!m_PreparedCB || !m_PreparedCB->IsValid() || !m_PreparedStampBuf || !m_PreparedStampBuf->IsValid()) {
            return RenderPassResult::Failed("TerrainDeformationPass: buffer ring exhausted");
        }

        RHITerrainDeformConstants c{};
        c.GridOriginAndSpan = glm::vec4(
            f.GridOriginRelXZ.x,
            f.GridOriginRelXZ.y,
            (std::max)(8.0f, f.GridWorldSpan),
            static_cast<float>(0));
        const uint32_t res = f.PreparedTargets.DeformWriteTex->GetWidth();
        std::memcpy(&c.GridOriginAndSpan.w, &res, sizeof(res));
        c.ScrollAndStampMeta = glm::ivec4(
            f.ScrollDeltaTexelsX,
            f.ScrollDeltaTexelsZ,
            static_cast<int32_t>(m_PreparedStamps.size()),
            f.ResetGrid ? 1 : 0);
        c.ClampAndDecay = glm::vec4(-24.0f, 8.0f, 1.0f, 0.0f);
        c.ControlFlags = glm::uvec4(f.ResetGrid ? 1u : 0u, 0u, 0u, 0u);

        if (!m_PreparedCB->UpdateData(&c, sizeof(c), 0u) ||
            !context.Graph->DeclareRead(GetName(), m_PreparedCB->GetCBV())) {
            return RenderPassResult::Failed("TerrainDeformationPass: CBV update/declare failed");
        }

        if (!m_PreparedStamps.empty()) {
            if (!m_PreparedStampBuf->UpdateData(
                    m_PreparedStamps.data(), m_PreparedStamps.size() * sizeof(TerrainDeformStampGPU), 0u)) {
                return RenderPassResult::Failed("TerrainDeformationPass: stamp buffer upload failed");
            }
        } else {
            TerrainDeformStampGPU zeroStamp{};
            (void)m_PreparedStampBuf->UpdateData(&zeroStamp, sizeof(zeroStamp), 0u);
        }

        (void)context.Graph->DeclareBuffer(
            GetName(), m_PreparedStampBuf->AcquireLease(),
            RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true, "TerrainDeformStamps");

        return {};
    }

    RenderPassResult TerrainDeformationPass::Record(const RenderPassContext& context) {
        if (!m_Frame.has_value() || !m_Frame->Enabled) {
            return {};
        }
        m_Recorder.SetContext(&context);
        const auto& f = *m_Frame;
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("TerrainDeformationPass: BeginPass failed");
        }

        if (m_Pipeline && m_PreparedCB && m_PreparedStampBuf &&
            f.PreparedTargets.DeformWriteTex && f.PreparedTargets.DeformWriteTex->IsValid()) {
            if (!m_DescRing.EnsureIdleSlot(false)) {
                return RenderPassResult::Failed("TerrainDeformationPass: descriptor ring busy");
            }
            auto* pool = m_DescRing.GetActivePool();
            auto* s1Set = m_DescRing.GetActiveSet(0u);
            nri::Descriptor* prevSrv = (f.PreparedTargets.HasPrevGrid && f.PreparedTargets.DeformPrevReadTex &&
                                        f.PreparedTargets.DeformPrevReadTex->IsValid())
                ? f.PreparedTargets.DeformPrevReadTex->GetSRV()
                : m_FallbackRG16FTex.GetSRV();
            nri::Descriptor* stampSrv = m_PreparedStampBuf->GetSRV();
            nri::Descriptor* outUav = f.PreparedTargets.DeformWriteTex->GetUAV();
            if (!pool || !s1Set || !prevSrv || !stampSrv || !outUav ||
                !pool->UpdateTexture(s1Set, 0u, 0u, prevSrv) ||
                !pool->UpdateBufferRange(s1Set, 1u, 0u, { stampSrv }) ||
                !pool->UpdateStorageTexture(s1Set, 2u, 0u, outUav)) {
                return RenderPassResult::Failed("TerrainDeformationPass: descriptor update failed");
            }

            auto& cmd = m_Recorder.Commands();
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
            cmd.SetPipeline(m_Pipeline);
            cmd.KeepAlive(m_PreparedCB->AcquireLease());
            cmd.KeepAlive(m_PreparedStampBuf->AcquireLease());
            cmd.KeepAlive(pool->AcquireLease());
            cmd.SetRootDescriptor(0u, m_PreparedCB->GetCBV(), 0u, nri::BindPoint::COMPUTE);
            pool->Bind(cmd.GetNative());
            if (!m_Recorder.BindDescriptor(0u, s1Set, nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("TerrainDeformationPass: descriptor bind failed");
            }
            const uint32_t res = f.PreparedTargets.DeformWriteTex->GetWidth();
            cmd.Dispatch((res + 7u) / 8u, (res + 7u) / 8u, 1u);
            if (f.DispatchCount) {
                ++(*f.DispatchCount);
            }
        }

        m_Recorder.Reset();
        m_PreparedCB = nullptr;
        m_PreparedStampBuf = nullptr;
        m_PreparedStamps.clear();
        m_Frame.reset();
        return {};
    }

    void TerrainDeformationPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_PreparedCB = nullptr;
        m_PreparedStampBuf = nullptr;
        m_PreparedStamps.clear();
        m_Frame.reset();
    }

} // namespace Kite::Passes
