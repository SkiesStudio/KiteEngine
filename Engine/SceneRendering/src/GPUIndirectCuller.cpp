#include <Kite/GPUIndirectCuller.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace Kite {
    namespace {
        struct alignas(16) CullPushConstants {
            uint32_t ViewCount           = 0u;
            uint32_t MaxBlocksPerView    = 0u;
            uint32_t ScratchBlocksStride = GPUIndirectCuller::kScratchBlocksPerView;
            uint32_t MaxEmitBlocks       = 0u;
            uint32_t MetaMask = 0u;
            uint32_t Pad[3]{};
        };
        static_assert(sizeof(CullPushConstants) == 32);
        static_assert(sizeof(CullPushConstants) / 4 + 2 <= 64); // Two descriptor tables.

        float UIntBitsToFloat(uint32_t bits) {
            float v = 0.0f;
            std::memcpy(&v, &bits, sizeof(v));
            return v;
        }

        glm::mat4 ReconstructMatrix(const glm::vec4& c0, const glm::vec4& c1, const glm::vec4& c2, const glm::vec4& c3) {
            glm::mat4 m(1.0f);
            m[0] = c0;
            m[1] = c1;
            m[2] = c2;
            m[3] = c3;
            return m;
        }

        bool CPUFrustumIntersectsBounds(const GPUCullViewDesc& view, const GPUInstanceData& inst, uint32_t modeFlags) {
            const float minAxisScale = std::max(1e-4f, std::min({
                glm::length(glm::vec3(inst.WorldCol0)),
                glm::length(glm::vec3(inst.WorldCol1)),
                glm::length(glm::vec3(inst.WorldCol2))
            }));
            const float localWpoMargin = std::max(0.0f, inst.LocalBoundsMaxAndPad.w) / minAxisScale;
            const glm::vec3 bMin = glm::vec3(inst.LocalBoundsMinAndScale) - glm::vec3(localWpoMargin);
            const glm::vec3 bMax = glm::vec3(inst.LocalBoundsMaxAndPad) + glm::vec3(localWpoMargin);
            if (!std::isfinite(bMin.x) || !std::isfinite(bMin.y) || !std::isfinite(bMin.z) ||
                !std::isfinite(bMax.x) || !std::isfinite(bMax.y) || !std::isfinite(bMax.z) ||
                bMin.x > bMax.x || bMin.y > bMax.y || bMin.z > bMax.z) {
                return true;
            }
            const glm::mat4 model = ReconstructMatrix(inst.WorldCol0, inst.WorldCol1, inst.WorldCol2, inst.WorldCol3);
            const glm::mat4 viewProj = ReconstructMatrix(view.ViewProjCol0, view.ViewProjCol1, view.ViewProjCol2, view.ViewProjCol3);
            const glm::mat4 clipM = viewProj * model;
            std::array<glm::vec4, 8> clips{};
            for (uint32_t i = 0u; i < 8u; ++i) {
                clips[i] = clipM * glm::vec4((i & 1u) ? bMax.x : bMin.x,
                                             (i & 2u) ? bMax.y : bMin.y,
                                             (i & 4u) ? bMax.z : bMin.z,
                                             1.0f);
                for (int c = 0; c < 4; ++c) {
                    if (!std::isfinite(clips[i][c])) return true;
                }
            }
            const bool allowBehindNear = (modeFlags & kGPUCullModeOrthoAllowBehindNear) != 0u;
            for (int plane = 0; plane < 6; ++plane) {
                if (plane == 4 && allowBehindNear) continue;
                bool outside = true;
                for (const auto& p : clips) {
                    const float v = (plane == 0) ? (p.x + p.w) :
                                    (plane == 1) ? (p.w - p.x) :
                                    (plane == 2) ? (p.y + p.w) :
                                    (plane == 3) ? (p.w - p.y) :
                                    (plane == 4) ? p.z : (p.w - p.z);
                    if (v >= 0.0f) {
                        outside = false;
                        break;
                    }
                }
                if (outside) return false;
            }
            return true;
        }

        float CPUComputeWorldError(const GPUInstanceData& inst, const glm::uvec4& lodSlice) {
            const float err = UIntBitsToFloat(lodSlice.w);
            if (err > 0.0f) return err * std::max(inst.LocalBoundsMinAndScale.w, 1e-6f);
            if (err < 0.0f) return (-err) * std::max(inst.WorldBoundsSphere.w, 0.0f);
            return 0.0f;
        }

        uint32_t CPUSelectCameraLOD(const GPUCullViewDesc& view,
                                    const GPUInstanceData& inst,
                                    const GPUGeometryLODRecord& lodRec,
                                    uint32_t lodCount,
                                    uint32_t modeFlags) {
            if (lodCount <= 1u || (inst.MaterialAndFlags.z & kGPUInstanceFlagForceLOD0) != 0u) return 0u;
            if ((modeFlags & kGPUCullModeUseInstanceLOD) != 0u) {
                const uint32_t preselected = (inst.MaterialAndFlags.y >> 8u) & 0xFFu;
                return std::min(preselected, lodCount - 1u);
            }
            if ((modeFlags & kGPUCullModeEnableGPUDiscreteLOD) == 0u || view.LODParams1.z < 0.5f) return 0u;

            const float safeRadius = std::max(inst.WorldBoundsSphere.w, 0.0f);
            const glm::mat4 viewMat = ReconstructMatrix(view.ViewCol0, view.ViewCol1, view.ViewCol2, view.ViewCol3);
            const glm::vec3 viewPos = glm::vec3(viewMat * glm::vec4(glm::vec3(inst.WorldBoundsSphere), 1.0f));
            const float depth = -viewPos.z;
            const float eyeDist = glm::length(viewPos);
            const float projY = view.LODParams0.x;
            const float safeNear = std::max(view.LODParams0.y, 0.01f);
            const float viewportHeight = std::max(view.LODParams0.z, 1.0f);
            const float coverageScale = std::max(view.LODParams0.w, 0.0f);

            if ((depth - safeRadius) <= safeNear || eyeDist <= (safeRadius + safeNear) || projY <= 1e-6f) {
                return 0u;
            }
            float screenHeightFraction = 1.0f;
            if (view.LODParams1.y > 0.5f) {
                const float denomSq = std::max(eyeDist * eyeDist - safeRadius * safeRadius, 1e-6f);
                screenHeightFraction = (safeRadius * projY) / std::sqrt(denomSq);
            } else {
                screenHeightFraction = safeRadius * projY;
            }
            screenHeightFraction = std::clamp(screenHeightFraction, 0.0f, 4.0f);
            const float effectiveCoverage = std::max(0.0f, screenHeightFraction * coverageScale);
            const uint32_t maxLOD = std::min(lodCount, 4u) - 1u;

            uint32_t chosen = 0u;
            for (uint32_t k = 1u; k <= maxLOD; ++k) {
                if (lodRec.LODSlices[k].y == 0u) break;
                if (effectiveCoverage < view.LODThresholds[static_cast<int>(k)]) chosen = k;
                else break;
            }
            const float maxPixelErr = std::max(view.LODParams1.x, 0.1f);
            const float pixelRatio = (safeRadius > 1e-6f)
                ? ((screenHeightFraction * 0.5f * viewportHeight) / safeRadius)
                : (0.5f * projY * viewportHeight);
            while (chosen > 0u) {
                const float worldErr = CPUComputeWorldError(inst, lodRec.LODSlices[chosen]);
                if (worldErr * pixelRatio > maxPixelErr) --chosen;
                else break;
            }
            return chosen;
        }

        uint32_t CPUSelectShadowLOD(const GPUCullViewDesc& view,
                                    const GPUInstanceData& inst,
                                    const GPUGeometryLODRecord& lodRec,
                                    uint32_t lodCount,
                                    uint32_t modeFlags) {
            if (lodCount <= 1u || (inst.MaterialAndFlags.z & kGPUInstanceFlagForceLOD0) != 0u) return 0u;
            if ((modeFlags & kGPUCullModeEnableGPUDiscreteLOD) == 0u || view.LODParams1.y < 0.5f) return 0u;

            const float radius = std::max(inst.WorldBoundsSphere.w, 0.0f);
            const bool isPersp = view.ViewCol1.w > 0.5f;
            float texelWorld = view.ViewCol1.y;
            if (isPersp) {
                const float dist = glm::length(glm::vec3(inst.WorldBoundsSphere) - glm::vec3(view.ViewCol0));
                const float safeNear = std::max(0.01f, view.ViewCol0.w);
                if ((dist - radius) <= safeNear) return 0u;
                const float projScaleY = (view.ViewCol1.x > 1e-6f) ? view.ViewCol1.x : 1.0f;
                texelWorld = (2.0f * dist) / std::max(projScaleY * std::max(view.LODParams1.z, 1.0f), 1.0f);
            }
            if (texelWorld <= 1e-7f) return 0u;

            float effectiveDiameter = (2.0f * radius) / texelWorld;
            const bool isCutout = (inst.MaterialAndFlags.z & kGPUInstanceFlagCutout) != 0u;
            const uint32_t cascadeIdx = static_cast<uint32_t>(view.ViewCol1.z);
            if (isCutout) effectiveDiameter *= std::max(1.0f, view.LODParams0.z);
            else if (!isPersp && cascadeIdx >= 2u) effectiveDiameter *= std::clamp(view.LODParams0.w, 0.1f, 1.0f);

            uint32_t maxLOD = std::min(lodCount, 4u) - 1u;
            if (isCutout) {
                const uint32_t cutoutCap = static_cast<uint32_t>(std::max(0.0f, view.LODParams1.x));
                maxLOD = std::min(maxLOD, cutoutCap);
            }
            uint32_t selected = 0u;
            for (uint32_t k = 1u; k <= maxLOD; ++k) {
                if (lodRec.LODSlices[k].y == 0u) break;
                if (effectiveDiameter < view.LODThresholds[static_cast<int>(k)]) selected = k;
                else break;
            }
            const float maxTexelErr = isCutout ? (view.LODParams0.x * view.LODParams0.y) : view.LODParams0.x;
            while (selected > 0u) {
                const float worldErr = CPUComputeWorldError(inst, lodRec.LODSlices[selected]);
                if ((worldErr / texelWorld) > maxTexelErr) --selected;
                else break;
            }
            return selected;
        }
    } // namespace

    GPUIndirectCuller::~GPUIndirectCuller() {
        Shutdown();
    }

    bool GPUIndirectCuller::Init(const GPUIndirectCullerDesc& desc) {
        Shutdown();
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources() || desc.MaxDrawCount == 0u || desc.MaxViews == 0u || desc.MaxCandidatesPerView == 0u) {
            m_Diagnostic = "GPU_CULLER_INIT: invalid device or capacity settings.";
            return false;
        }

        m_Desc = desc;
        m_Desc.MaxCandidatesPerView = std::min<uint32_t>(desc.MaxCandidatesPerView, 65536u);
        m_Desc.FrameSlotCount = std::clamp(desc.FrameSlotCount, 1u, 8u);

        RHI::RHIIndirectCommandBatchDesc batchDesc{};
        batchDesc.MaxDrawCount = m_Desc.MaxDrawCount;
        batchDesc.FrameSlotCount = m_Desc.FrameSlotCount;
        batchDesc.CommandStride = sizeof(nri::DrawIndexedDesc);
        batchDesc.RequestedMode = m_Desc.RequestedCountMode;
        batchDesc.ByteAddress = false;
        batchDesc.CountCapacity = std::min<uint32_t>(4096u, m_Desc.MaxViews * 2u);
        batchDesc.EnableInstanceLookup = true;
        batchDesc.MaxInstanceLookupCount = m_Desc.MaxDrawCount;
        batchDesc.DebugName = m_Desc.DebugName + "_Batch";
        if (!m_Batch.Init(batchDesc)) {
            m_Diagnostic = "GPU_CULLER_INIT: failed to allocate RHIIndirectCommandBatch.";
            return false;
        }

        RHI::RHIDescriptorRingDesc ringDesc{};
        ringDesc.MinSlots = m_Desc.FrameSlotCount;
        ringDesc.MaxSlots = m_Desc.FrameSlotCount;
        ringDesc.PoolDesc.MaxDescriptorSets = 8u;
        ringDesc.PoolDesc.MaxStructuredBuffers = 8u;
        ringDesc.PoolDesc.MaxStorageStructuredBuffers = 12u;
        ringDesc.DebugName = m_Desc.DebugName + "_DescRing";
        if (!m_DescriptorRing.Init(ringDesc)) {
            Shutdown();
            m_Diagnostic = "GPU_CULLER_INIT: failed to allocate descriptor ring.";
            return false;
        }

        {
            nri::RootConstantDesc rc{};
            rc.registerIndex = 0u;
            rc.size = sizeof(CullPushConstants);
            rc.shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorRangeDesc space2Ranges[2]{};
            space2Ranges[0] = { 5u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER };
            space2Ranges[1] = { 0u, 5u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER };

            nri::DescriptorRangeDesc space8Ranges[1]{};
            space8Ranges[0] = { 0u, 4u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER };

            nri::DescriptorSetDesc sets[2]{};
            sets[0] = { 2u, space2Ranges, 2u };
            sets[1] = { 8u, space8Ranges, 1u };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &rc;
            pl.rootConstantNum = 1u;
            pl.descriptorSets = sets;
            pl.descriptorSetNum = 2u;
            pl.shaderStages = nri::StageBits::COMPUTE_SHADER;
            if (!m_ComputeLayout.Init(pl)) {
                Shutdown();
                m_Diagnostic = "GPU_CULLER_INIT: failed to initialize compute pipeline layout.";
                return false;
            }
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            Shutdown();
            m_Diagnostic = "GPU_CULLER_INIT: failed to initialize RHIShaderCompiler.";
            return false;
        }
        const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("GPUFrustumLODCull.hlsl", loaded, &loadErr)) {
            Shutdown();
            m_Diagnostic = "GPU_CULLER_INIT: failed to load GPUFrustumLODCull.hlsl: " + loadErr;
            return false;
        }
        auto compileEntry = [&](const char* entry, RHI::RHIShaderBytecode& out) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = loaded.Source;
            cd.SourcePath = loaded.VirtualPath;
            cd.IncludeDirs = loaded.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            const auto res = compiler.Compile(cd);
            if (!res.Success) {
                m_Diagnostic = std::string("GPU_CULLER_SHADER(") + entry + "): " + res.ErrorMessage;
                return false;
            }
            out = res.Bytecode;
            return out.IsValid();
        };

        RHI::RHIShaderBytecode evalBC, scanBC, emitBC;
        if (!compileEntry("EvaluateAndBlockScanCS", evalBC) ||
            !compileEntry("ScanBlockSumsCS", scanBC) ||
            !compileEntry("EmitIndirectCS", emitBC)) {
            Shutdown();
            return false;
        }

        auto& psoCache = RHI::RHIPipelineCache::Get();
        m_EvalScanPSO = psoCache.GetOrCreateComputePipeline({ &m_ComputeLayout, evalBC });
        m_ScanBlocksPSO = psoCache.GetOrCreateComputePipeline({ &m_ComputeLayout, scanBC });
        m_EmitIndirectPSO = psoCache.GetOrCreateComputePipeline({ &m_ComputeLayout, emitBC });
        if (!m_EvalScanPSO || !m_ScanBlocksPSO || !m_EmitIndirectPSO) {
            Shutdown();
            m_Diagnostic = "GPU_CULLER_INIT: failed to create compute pipelines.";
            return false;
        }

        const GPUInstanceCullMeta neutral{};
        if (!m_FallbackCullMetaBuffer.Init(RHI::RHIBufferDesc::Structured(1u, sizeof(neutral), false,
                RHI::RHIMemoryLocation::HostUpload, "IndirectNeutralCullMeta"), &neutral)) return false;

        if (!m_FallbackFoliageMetaBuffer.Init(RHI::RHIBufferDesc::Structured(
                1u,
                sizeof(GPUFoliageInstanceMeta),
                false,
                RHI::RHIMemoryLocation::HostUpload,
                (m_Desc.DebugName.empty() ? "GPUIndirectCuller" : m_Desc.DebugName) + "_FallbackFoliageMeta"))) {
            Shutdown();
            m_Diagnostic = "GPU_CULLER_INIT: failed to allocate fallback foliage meta buffer.";
            return false;
        }
        {
            const GPUFoliageInstanceMeta emptyMeta{};
            (void)m_FallbackFoliageMetaBuffer.UpdateData(&emptyMeta, sizeof(emptyMeta), 0ull);
        }

        m_SlotScratch.resize(m_DescriptorRing.GetSlotCount());
        const uint32_t initViews = std::max(1u, std::min(m_Desc.MaxViews, 16u));
        const uint32_t initDecisions = std::max(256u, initViews * std::min(m_Desc.MaxCandidatesPerView, 256u));
        const uint32_t initBlockSums = initViews * kScratchBlocksPerView;
        for (size_t i = 0; i < m_SlotScratch.size(); ++i) {
            if (!EnsureSlotCapacity(i, initViews, initDecisions, initBlockSums)) {
                Shutdown();
                return false;
            }
        }

        m_DeviceEpoch = device.GetEpoch();
        m_Diagnostic.clear();
        return true;
    }

    void GPUIndirectCuller::Shutdown() {
        m_Prepared = false;
        m_PreparedViewCount = 0u;
        m_PreparedViews.clear();
        m_ActiveInstanceLease.Reset();
        m_ActiveInstanceSRV = nullptr;
        m_ActiveArenaLease.Reset();
        m_ActiveArenaSRV = nullptr;
        m_ActiveCullMetaLease.Reset();
        m_FallbackCullMetaBuffer.Shutdown();
        m_ActiveFoliageMetaLease.Reset();
        m_ActiveFoliageMetaSRV = nullptr;
        m_FallbackFoliageMetaBuffer.Shutdown();
        m_SlotScratch.clear();
        m_EvalScanPSO = nullptr;
        m_ScanBlocksPSO = nullptr;
        m_EmitIndirectPSO = nullptr;
        m_ComputeLayout.Shutdown();
        m_DescriptorRing.Shutdown();
        m_Batch.Shutdown();
        m_DeviceEpoch = 0ull;
    }

    bool GPUIndirectCuller::IsValid() const {
        return m_DeviceEpoch != 0ull &&
               m_DeviceEpoch == RHI::RHIDevice::Get().GetEpoch() &&
               m_Batch.IsValid() &&
               m_DescriptorRing.IsValid() &&
               m_ComputeLayout.IsValid() &&
               m_EvalScanPSO != nullptr &&
               m_ScanBlocksPSO != nullptr &&
               m_EmitIndirectPSO != nullptr;
    }

    bool GPUIndirectCuller::EnsureSlotCapacity(size_t slotIdx,
                                               uint32_t viewCount,
                                               uint32_t totalDecisions,
                                               uint32_t totalBlockSums) {
        if (slotIdx >= m_SlotScratch.size()) return false;
        SlotScratch& sc = m_SlotScratch[slotIdx];
        const uint32_t reqViews = std::max(1u, viewCount);
        const uint32_t reqDecisions = std::max(1u, totalDecisions);
        const uint32_t reqBlockSums = std::max(1u, totalBlockSums);

        if (!sc.ViewBuffer.IsValid() || sc.ViewCapacity < reqViews) {
            uint32_t cap = std::max(reqViews, sc.ViewCapacity ? sc.ViewCapacity * 2u : 16u);
            RHI::RHIBuffer buf;
            if (!buf.Init(RHI::RHIBufferDesc::Structured(
                    cap, sizeof(GPUCullViewDesc), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_Views_" + std::to_string(slotIdx)))) {
                m_Diagnostic = "GPU_CULLER_ALLOC: ViewBuffer init failed.";
                return false;
            }
            sc.ViewBuffer = std::move(buf);
            sc.ViewCapacity = cap;
        }
        if (!sc.DecisionsBuffer.IsValid() || sc.DecisionCapacity < reqDecisions) {
            uint32_t cap = std::max(reqDecisions, sc.DecisionCapacity ? sc.DecisionCapacity * 2u : 4096u);
            RHI::RHIBuffer buf;
            if (!buf.Init(RHI::RHIBufferDesc::Structured(
                    cap, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_Decisions_" + std::to_string(slotIdx)))) {
                m_Diagnostic = "GPU_CULLER_ALLOC: DecisionsBuffer init failed.";
                return false;
            }
            sc.DecisionsBuffer = std::move(buf);
            sc.DecisionCapacity = cap;
        }
        if (!sc.BlockSumsBuffer.IsValid() || sc.BlockSumCapacity < reqBlockSums) {
            uint32_t cap = std::max(reqBlockSums, sc.BlockSumCapacity ? sc.BlockSumCapacity * 2u : kScratchBlocksPerView * 16u);
            RHI::RHIBuffer buf;
            if (!buf.Init(RHI::RHIBufferDesc::Structured(
                    cap, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_BlockSums_" + std::to_string(slotIdx)))) {
                m_Diagnostic = "GPU_CULLER_ALLOC: BlockSumsBuffer init failed.";
                return false;
            }
            sc.BlockSumsBuffer = std::move(buf);
            sc.BlockSumCapacity = cap;
        }
        return true;
    }

    bool GPUIndirectCuller::Prepare(const GPUInstanceStreamSlice& instanceSlice,
                                    const UnifiedGeometryArena& arena,
                                    std::span<const GPUCullViewDesc> views) {
        m_Prepared = false;
        m_PreparedViewCount = 0u;
        m_PreparedViews.clear();
        m_Diagnostic.clear();

        if (!IsValid() || !instanceSlice.Valid || !instanceSlice.Buffer || !arena.IsValid()) {
            m_Diagnostic = "GPU_CULLER_PREPARE: invalid culler, instance slice, or arena.";
            return false;
        }
        if (views.empty() || views.size() > m_Desc.MaxViews) {
            m_Diagnostic = "GPU_CULLER_PREPARE: invalid view count.";
            return false;
        }

        if (!m_DescriptorRing.EnsureIdleSlot(false)) {
            m_Diagnostic = "GPU_CULLER_PREPARE: failed to acquire idle descriptor ring slot.";
            return false;
        }
        const size_t slotIdx = m_DescriptorRing.GetActiveSlotIndex();
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool || slotIdx >= m_Batch.GetFrameSlotCount() || slotIdx >= m_SlotScratch.size()) {
            m_Diagnostic = "GPU_CULLER_PREPARE: slot mismatch.";
            return false;
        }

        uint32_t maxCandPerView = 0u;
        uint32_t maxArgCapPerView = 0u;
        uint32_t totalDecisionEnd = 0u;
        for (const auto& v : views) {
            if (uint64_t(v.RangeParams.x) + v.RangeParams.y > instanceSlice.InstanceCount ||
                v.RangeParams.y > m_Desc.MaxCandidatesPerView) {
                m_Diagnostic = "GPU_CULLER_PREPARE: candidate count exceeds MaxCandidatesPerView.";
                return false;
            }
            if (v.RangeParams.z + v.RangeParams.w > m_Desc.MaxDrawCount ||
                v.OutputParams.x + v.RangeParams.w > m_Desc.MaxDrawCount) {
                m_Diagnostic = "GPU_CULLER_PREPARE: arg/lookup range exceeds MaxDrawCount.";
                return false;
            }
            if (v.OutputParams.y >= m_Batch.GetCountCapacity() ||
                v.OutputParams.z >= m_Batch.GetCountCapacity()) {
                m_Diagnostic = "GPU_CULLER_PREPARE: count slot exceeds CountCapacity.";
                return false;
            }
            maxCandPerView = std::max(maxCandPerView, v.RangeParams.y);
            maxArgCapPerView = std::max(maxArgCapPerView, v.RangeParams.w);
            totalDecisionEnd = std::max(totalDecisionEnd, v.PolicyFlags.w + v.RangeParams.y);
        }

        const uint32_t viewCount = static_cast<uint32_t>(views.size());
        const uint32_t totalBlockSums = viewCount * kScratchBlocksPerView;
        if (!EnsureSlotCapacity(slotIdx, viewCount, totalDecisionEnd, totalBlockSums)) {
            return false;
        }

        m_PreparedViews.assign(views.begin(), views.end());
        if (!UsesHardwareCountBuffer()) {
            for (auto& v : m_PreparedViews) {
                v.PolicyFlags.z |= kGPUCullModeZeroUnusedFixedCount;
            }
        }

        SlotScratch& sc = m_SlotScratch[slotIdx];
        if (!sc.ViewBuffer.UpdateData(m_PreparedViews.data(), static_cast<uint64_t>(viewCount) * sizeof(GPUCullViewDesc))) {
            m_Diagnostic = "GPU_CULLER_PREPARE: ViewBuffer UpdateData failed.";
            return false;
        }

        if (!sc.Space2Set) sc.Space2Set = pool->AllocateDescriptorSet(m_ComputeLayout, 0u);
        if (!sc.Space8Set) sc.Space8Set = pool->AllocateDescriptorSet(m_ComputeLayout, 1u);
        if (!sc.Space2Set || !sc.Space8Set) {
            m_Diagnostic = "GPU_CULLER_PREPARE: descriptor set allocation failed.";
            return false;
        }

        auto coversSlice = [&](const RHI::RHIBuffer* buffer, size_t stride) {
            return buffer && buffer->IsValid() && buffer->GetDesc().StructureStride == stride &&
                buffer->GetSize() >= instanceSlice.InstanceCount * stride;
        };
        const bool hasCull = coversSlice(instanceSlice.CullMetaBuffer, sizeof(GPUInstanceCullMeta));
        const auto* cullBuffer = hasCull ? instanceSlice.CullMetaBuffer : &m_FallbackCullMetaBuffer;
        const bool hasMetaBuf = coversSlice(instanceSlice.FoliageMetaBuffer, sizeof(GPUFoliageInstanceMeta));
        m_MetaMask = (hasMetaBuf ? 1u : 0u) | (hasCull ? 2u : 0u);
        m_ActiveCullMetaLease = cullBuffer->AcquireLease();
        nri::Descriptor* metaSRV = hasMetaBuf ? instanceSlice.FoliageMetaBuffer->GetSRV() : m_FallbackFoliageMetaBuffer.GetSRV();
        const RHI::RHIResourceLease metaLease = hasMetaBuf ? instanceSlice.FoliageMetaLease : m_FallbackFoliageMetaBuffer.AcquireLease();

        const uint32_t batchSlot = static_cast<uint32_t>(slotIdx);
        auto* argBuf = m_Batch.GetArgumentBuffer(batchSlot);
        auto* cntBuf = m_Batch.GetCountBuffer(batchSlot);
        auto* lkpBuf = m_Batch.GetInstanceLookupBuffer(batchSlot);
        if (!argBuf || !cntBuf || !lkpBuf || !metaSRV ||
            !pool->UpdateStructuredBuffer(sc.Space2Set, 0u, 0u, sc.ViewBuffer.GetSRV()) ||
            !pool->UpdateBufferRange(sc.Space2Set, 1u, 0u, {
                argBuf->GetUAV(),
                cntBuf->GetUAV(),
                lkpBuf->GetUAV(),
                sc.DecisionsBuffer.GetUAV(),
                sc.BlockSumsBuffer.GetUAV()
            }) ||
            !pool->UpdateBufferRange(sc.Space8Set, 0u, 0u, {
                instanceSlice.Buffer->GetSRV(),
                arena.GetSRV(),
                metaSRV,
                cullBuffer->GetSRV()
            })) {
            m_Diagnostic = "GPU_CULLER_PREPARE: descriptor set update failed.";
            return false;
        }

        m_ActiveSlot = batchSlot;
        m_PreparedViewCount = viewCount;
        m_MaxBlocksThisFrame = std::max(1u, (maxCandPerView + 255u) / 256u);
        m_MaxEmitBlocksThisFrame = std::max(
            m_MaxBlocksThisFrame,
            UsesHardwareCountBuffer() ? 1u : std::max(1u, (maxArgCapPerView + 255u) / 256u));
        m_ActiveInstanceLease = instanceSlice.BufferLease;
        m_ActiveInstanceSRV = instanceSlice.Buffer->GetSRV();
        m_ActiveArenaLease = arena.AcquireBufferLease();
        m_ActiveArenaSRV = arena.GetSRV();
        m_ActiveFoliageMetaLease = metaLease;
        m_ActiveFoliageMetaSRV = metaSRV;
        m_Prepared = true;
        return true;
    }

    bool GPUIndirectCuller::DeclareCullPass(RenderGraph& graph, std::string_view passName) const {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        return M23GraphContract::DeclareBufferRole(
                   graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                   m_ActiveInstanceLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               M23GraphContract::DeclareBufferRole(
                   graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                   m_ActiveArenaLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, m_ActiveCullMetaLease, RHI::RHIAccess::ShaderResourceRead) &&
               (!m_ActiveFoliageMetaLease.IsLive() ||
                graph.DeclareBuffer(passName, m_ActiveFoliageMetaLease, RHI::RHIAccess::ShaderResourceRead)) &&
               graph.DeclareBuffer(passName, sc.ViewBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
               M23GraphContract::DeclareBufferRole(
                   graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                   m_Batch.AcquireArgumentLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               M23GraphContract::DeclareBufferRole(
                   graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                   m_Batch.AcquireCountLease(m_ActiveSlot), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, m_Batch.AcquireInstanceLookupLease(m_ActiveSlot),
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, sc.DecisionsBuffer.AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, sc.BlockSumsBuffer.AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
    }

    bool GPUIndirectCuller::DeclareDrawPassReads(RenderGraph& graph, std::string_view passName) const {
        if (!m_Prepared) return false;
        if (!M23GraphContract::DeclareBufferRole(
                graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                m_Batch.AcquireArgumentLease(m_ActiveSlot), RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true)) {
            return false;
        }
        if (m_Batch.UsesHardwareCountBuffer()) {
            if (!M23GraphContract::DeclareBufferRole(
                    graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                    m_Batch.AcquireCountLease(m_ActiveSlot), RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true)) {
                return false;
            }
        }
        if (!graph.DeclareBuffer(passName, m_Batch.AcquireInstanceLookupLease(m_ActiveSlot),
                                 RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::ShaderResourceRead) ||
            !M23GraphContract::DeclareBufferRole(
                graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                m_ActiveInstanceLease, RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) ||
            !M23GraphContract::DeclareBufferRole(
                graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                m_ActiveArenaLease,
                RHI::RHIAccess::ShaderResourceRead | RHI::RHIAccess::VertexBuffer | RHI::RHIAccess::IndexBuffer,
                RenderGraph::Access::Read, true)) {
            return false;
        }
        return true;
    }

    bool GPUIndirectCuller::RecordCull(RHI::RHICommandBuffer& commands) {
        if (!m_Prepared || m_ActiveSlot >= m_SlotScratch.size()) return false;
        auto* pool = m_DescriptorRing.GetActivePool();
        const SlotScratch& sc = m_SlotScratch[m_ActiveSlot];
        if (!pool || !sc.Space2Set || !sc.Space8Set) return false;

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ComputeLayout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, sc.Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, sc.Space8Set, nri::BindPoint::COMPUTE);

        CullPushConstants push{};
        push.ViewCount = m_PreparedViewCount;
        push.MaxBlocksPerView = m_MaxBlocksThisFrame;
        push.ScratchBlocksStride = kScratchBlocksPerView;
        push.MaxEmitBlocks = m_MaxEmitBlocksThisFrame;
        push.MetaMask = m_MetaMask;
        commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);

        RHI::RHIBarrierGroup uavBarrier;
        uavBarrier.AddGlobal({
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIPipelineStage::ComputeShader,
            RHI::RHIPipelineStage::ComputeShader
        });

        commands.SetPipeline(m_EvalScanPSO);
        commands.Dispatch(m_MaxBlocksThisFrame, m_PreparedViewCount, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_ScanBlocksPSO);
        commands.Dispatch(1u, m_PreparedViewCount, 1u);
        commands.PipelineBarrier(uavBarrier);

        commands.SetPipeline(m_EmitIndirectPSO);
        commands.Dispatch(m_MaxEmitBlocksThisFrame, m_PreparedViewCount, 1u);
        return commands.IsRecording();
    }

    bool GPUIndirectCuller::BindInstanceLookupVertexStream(RHI::RHICommandBuffer& commands, uint32_t streamSlot) const {
        if (!m_Prepared) return false;
        const auto* lkpBuf = m_Batch.GetInstanceLookupBuffer(m_ActiveSlot);
        if (!lkpBuf || !lkpBuf->IsValid() || !commands.KeepAlive(lkpBuf->AcquireLease())) return false;
        commands.SetVertexBuffer(static_cast<uint16_t>(streamSlot), lkpBuf->GetNative(), 0ull, sizeof(uint32_t));
        return true;
    }

    bool GPUIndirectCuller::RecordDrawIndexed(RHI::RHICommandBuffer& commands, uint32_t preparedViewIndex) const {
        if (!m_Prepared || preparedViewIndex >= m_PreparedViews.size()) return false;
        const auto& v = m_PreparedViews[preparedViewIndex];
        if (v.RangeParams.w == 0u) return true;
        const uint64_t argOffset = static_cast<uint64_t>(v.RangeParams.z) * sizeof(nri::DrawIndexedDesc);
        const uint64_t countOffset = static_cast<uint64_t>(v.OutputParams.y) * sizeof(uint32_t);
        return m_Batch.RecordDrawIndexed(commands, m_ActiveSlot, v.RangeParams.w, argOffset, countOffset);
    }

    void GPUIndirectCuller::StampCompletion(RHI::RHICompletionToken token) {
        m_DescriptorRing.StampActiveCompletion(token);
        m_Prepared = false;
    }

    const RHI::RHIBuffer* GPUIndirectCuller::GetActiveArgumentBuffer() const {
        return m_Batch.GetArgumentBuffer(m_ActiveSlot);
    }

    const RHI::RHIBuffer* GPUIndirectCuller::GetActiveCountBuffer() const {
        return m_Batch.GetCountBuffer(m_ActiveSlot);
    }

    const RHI::RHIBuffer* GPUIndirectCuller::GetActiveInstanceLookupBuffer() const {
        return m_Batch.GetInstanceLookupBuffer(m_ActiveSlot);
    }

    GPUCullViewDesc GPUIndirectCuller::BuildCameraCullView(const glm::mat4& viewMatrix,
                                                           const glm::mat4& projMatrixZO,
                                                           float nearClip,
                                                           uint32_t viewportWidth,
                                                           uint32_t viewportHeight,
                                                           const LODSelectionPolicy& lodPolicy,
                                                           uint32_t candidateBase,
                                                           uint32_t candidateCount,
                                                           uint32_t argBase,
                                                           uint32_t argCapacity,
                                                           uint32_t lookupBase,
                                                           uint32_t countSlot,
                                                           uint32_t totalVisibleSlot,
                                                           uint32_t decisionBase,
                                                           uint32_t bucketFilter,
                                                           uint32_t requiredFlags,
                                                           uint32_t excludedFlags,
                                                           uint32_t extraModeFlags) {
        GPUCullViewDesc d{};
        const glm::mat4 vp = projMatrixZO * viewMatrix;
        PackMatrixColumns(vp, d.ViewProjCol0, d.ViewProjCol1, d.ViewProjCol2, d.ViewProjCol3);
        PackMatrixColumns(viewMatrix, d.ViewCol0, d.ViewCol1, d.ViewCol2, d.ViewCol3);

        const float projY = std::abs(projMatrixZO[1][1]);
        const float safeNear = (std::isfinite(nearClip) && nearClip > 0.0f) ? nearClip : 0.01f;
        const float safeH = static_cast<float>(std::max(1u, viewportHeight));
        const float refH = std::max(1.0f, lodPolicy.ReferenceViewportHeight);
        const float resScale = std::clamp(safeH / refH, lodPolicy.MinResolutionScale, lodPolicy.MaxResolutionScale);
        const float biasFactor = std::exp2(std::clamp(lodPolicy.LODBias, -8.0f, 8.0f));
        const bool isPersp = std::abs(projMatrixZO[2][3]) > 0.5f;
        d.CullPolicy = {float(viewportWidth), 0.0f, 1.0f, isPersp ? 1.0f : 0.0f};

        d.LODParams0 = glm::vec4(projY, safeNear, safeH, resScale * biasFactor);
        d.LODParams1 = glm::vec4(lodPolicy.MaxProjectedPixelError, isPersp ? 1.0f : 0.0f, lodPolicy.Enabled ? 1.0f : 0.0f, 0.0f);
        d.LODThresholds = glm::vec4(
            lodPolicy.CoverageThresholds[0],
            lodPolicy.CoverageThresholds[1],
            lodPolicy.CoverageThresholds[2],
            lodPolicy.CoverageThresholds[3]);
        d.RangeParams = glm::uvec4(candidateBase, candidateCount, argBase, argCapacity);
        d.OutputParams = glm::uvec4(lookupBase, countSlot, totalVisibleSlot, bucketFilter);
        d.PolicyFlags = glm::uvec4(requiredFlags, excludedFlags, extraModeFlags & ~kGPUCullModeShadowView, decisionBase);
        return d;
    }

    GPUCullViewDesc GPUIndirectCuller::BuildShadowCullView(const ShadowDepthView& shadowView,
                                                           const ShadowLODSelectionPolicy& shadowPolicy,
                                                           uint32_t candidateBase,
                                                           uint32_t candidateCount,
                                                           uint32_t argBase,
                                                           uint32_t argCapacity,
                                                           uint32_t lookupBase,
                                                           uint32_t countSlot,
                                                           uint32_t totalVisibleSlot,
                                                           uint32_t decisionBase,
                                                           uint32_t bucketFilter,
                                                           uint32_t requiredFlags,
                                                           uint32_t excludedFlags,
                                                           uint32_t extraModeFlags) {
        GPUCullViewDesc d{};
        PackMatrixColumns(shadowView.Matrix, d.ViewProjCol0, d.ViewProjCol1, d.ViewProjCol2, d.ViewProjCol3);

        const bool isPersp = (shadowView.ProjectionKind == ShadowViewProjectionKind::PerspectiveLocal);
        float texelWorld = shadowView.TexelWorldSize;
        if (!isPersp && !(texelWorld > 0.0f) && shadowView.Size > 0u) {
            const float col0Len = glm::length(glm::vec3(shadowView.Matrix[0][0], shadowView.Matrix[1][0], shadowView.Matrix[2][0]));
            if (col0Len > 1e-6f) {
                texelWorld = (2.0f / col0Len) / static_cast<float>(shadowView.Size);
            }
        }

        d.ViewCol0 = glm::vec4(shadowView.LightPosition, shadowView.NearPlane);
        d.ViewCol1 = glm::vec4(shadowView.ProjScaleY, texelWorld, static_cast<float>(shadowView.CascadeIndex), isPersp ? 1.0f : 0.0f);
        d.LODParams0 = glm::vec4(
            shadowPolicy.MaxTexelError,
            shadowPolicy.CutoutErrorScale,
            shadowPolicy.CutoutCoverageBoost,
            shadowPolicy.FarCascadeCoverageScale);
        d.LODParams1 = glm::vec4(
            static_cast<float>(shadowPolicy.CutoutMaxLOD),
            shadowPolicy.Enabled ? 1.0f : 0.0f,
            static_cast<float>(std::max(1u, shadowView.Size)),
            0.0f);
        d.LODThresholds = glm::vec4(
            shadowPolicy.TexelDiameterThresholds[0],
            shadowPolicy.TexelDiameterThresholds[1],
            shadowPolicy.TexelDiameterThresholds[2],
            shadowPolicy.TexelDiameterThresholds[3]);
        d.RangeParams = glm::uvec4(candidateBase, candidateCount, argBase, argCapacity);
        d.OutputParams = glm::uvec4(lookupBase, countSlot, totalVisibleSlot, bucketFilter);
        uint32_t effectiveExcluded = excludedFlags;
        if (!isPersp && shadowView.CascadeIndex >= 2u) {
            effectiveExcluded |= kGPUInstanceFlagShadowNearOnly;
        }
        d.PolicyFlags = glm::uvec4(requiredFlags, effectiveExcluded, extraModeFlags | kGPUCullModeShadowView, decisionBase);
        return d;
    }

    std::vector<GPUCullReferenceViewOutput> GPUIndirectCuller::EvaluateReferenceCPU(
        std::span<const GPUInstanceData> instances,
        std::span<const GPUGeometryLODRecord> lodRecordsByInstance,
        std::span<const GPUCullViewDesc> views,
        std::span<const GPUFoliageInstanceMeta> foliageMeta) {
        std::vector<GPUCullReferenceViewOutput> results(views.size());
        for (size_t vi = 0; vi < views.size(); ++vi) {
            const auto& v = views[vi];
            auto& out = results[vi];
            const uint32_t base = v.RangeParams.x;
            const uint32_t count = v.RangeParams.y;
            const uint32_t cap = v.RangeParams.w;
            const uint32_t mode = v.PolicyFlags.z;

            for (uint32_t ci = 0u; ci < count; ++ci) {
                const uint32_t instIdx = base + ci;
                if (instIdx >= instances.size() || instIdx >= lodRecordsByInstance.size()) continue;
                const auto& inst = instances[instIdx];
                const uint32_t flags = inst.MaterialAndFlags.z;
                const uint32_t bucket = inst.MaterialAndFlags.w;
                if ((flags & v.PolicyFlags.x) != v.PolicyFlags.x) continue;
                if ((flags & v.PolicyFlags.y) != 0u) continue;
                if (v.OutputParams.w != kGPUPipelineBucketWildcard && bucket != v.OutputParams.w) continue;
                if (v.Reserved0.x != 0u && inst.MaterialAndFlags.x != v.Reserved0.x) continue;

                if ((mode & kGPUCullModeShadowView) == 0u &&
                    (flags & kGPUInstanceFlagInstancedFoliage) != 0u) {
                    const float cullDist = (instIdx < foliageMeta.size())
                        ? foliageMeta[instIdx].CullDistance
                        : 0.0f;
                    if (cullDist > 0.0f) {
                        const glm::mat4 viewMat = ReconstructMatrix(v.ViewCol0, v.ViewCol1, v.ViewCol2, v.ViewCol3);
                        const glm::vec3 viewPos = glm::vec3(viewMat * glm::vec4(glm::vec3(inst.WorldBoundsSphere), 1.0f));
                        if (glm::length(viewPos) >= cullDist) continue;
                    }
                }

                if ((mode & kGPUCullModeEnableFrustum) != 0u && !CPUFrustumIntersectsBounds(v, inst, mode)) {
                    continue;
                }

                const uint32_t lodCount = std::max(1u, inst.MaterialAndFlags.y & 0xFFu);
                const auto& lodRec = lodRecordsByInstance[instIdx];
                const uint32_t chosenLOD = ((mode & kGPUCullModeShadowView) != 0u)
                    ? CPUSelectShadowLOD(v, inst, lodRec, lodCount, mode)
                    : CPUSelectCameraLOD(v, inst, lodRec, lodCount, mode);

                if (out.TotalVisibleCount < cap) {
                    const auto& sl = lodRec.LODSlices[std::min(chosenLOD, 3u)];
                    nri::DrawIndexedDesc cmd{};
                    cmd.indexNum = sl.y;
                    cmd.instanceNum = 1u;
                    cmd.baseIndex = sl.x;
                    cmd.baseVertex = static_cast<int32_t>(sl.z);
                    cmd.baseInstance = v.OutputParams.x + out.EmittedCount;
                    out.Commands.push_back(cmd);
                    out.InstanceIndices.push_back(instIdx);
                    out.SelectedLODs.push_back(chosenLOD);
                    ++out.EmittedCount;
                } else {
                    out.Overflowed = true;
                }
                ++out.TotalVisibleCount;
            }
        }
        return results;
    }

} // namespace Kite
