#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/GPUSplineClusterDeformer.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VSMPageCache.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Kite {

    namespace {

        uint64_t AlignUp(uint64_t value, uint64_t alignment) noexcept {
            return (value + (alignment - 1ull)) & ~(alignment - 1ull);
        }

        void ComputeConservativeLocalBoundsFromPalette(const glm::vec3& bindMin,
                                                       const glm::vec3& bindMax,
                                                       std::span<const RenderPackedBoneMatrix3x4> palette,
                                                       bool isDualQuaternion,
                                                       glm::vec3& outLocalMin,
                                                       glm::vec3& outLocalMax) noexcept {
            if (palette.empty()) {
                outLocalMin = bindMin - glm::vec3(1e-3f);
                outLocalMax = bindMax + glm::vec3(1e-3f);
                return;
            }
            glm::vec3 mn(std::numeric_limits<float>::max());
            glm::vec3 mx(-std::numeric_limits<float>::max());
            for (const auto& mat : palette) {
                for (int c = 0; c < 8; ++c) {
                    const glm::vec4 p(
                        (c & 1) ? bindMax.x : bindMin.x,
                        (c & 2) ? bindMax.y : bindMin.y,
                        (c & 4) ? bindMax.z : bindMin.z,
                        1.0f);
                    const glm::vec3 q(
                        glm::dot(mat.Row0, p),
                        glm::dot(mat.Row1, p),
                        glm::dot(mat.Row2, p));
                    mn = glm::min(mn, q);
                    mx = glm::max(mx, q);
                }
            }
            const glm::vec3 extent = glm::max(mx - mn, glm::vec3(0.0f));
            const float dqsPad = isDualQuaternion ? (0.08f * glm::length(extent) + 0.02f) : 0.0f;
            const glm::vec3 pad(0.05f + dqsPad);
            outLocalMin = mn - pad;
            outLocalMax = mx + pad;
        }

        void TransformAABB(const glm::vec3& localMin,
                           const glm::vec3& localMax,
                           const glm::mat4& transform,
                           glm::vec3& outWorldMin,
                           glm::vec3& outWorldMax) noexcept {
            glm::vec3 mn(std::numeric_limits<float>::max());
            glm::vec3 mx(-std::numeric_limits<float>::max());
            for (int c = 0; c < 8; ++c) {
                const glm::vec3 p(
                    (c & 1) ? localMax.x : localMin.x,
                    (c & 2) ? localMax.y : localMin.y,
                    (c & 4) ? localMax.z : localMin.z);
                const glm::vec3 wp = glm::vec3(transform * glm::vec4(p, 1.0f));
                mn = glm::min(mn, wp);
                mx = glm::max(mx, wp);
            }
            outWorldMin = mn;
            outWorldMax = mx;
        }

    } // namespace

    ComputeSkinningArena::ComputeSkinningArena()
        : m_StagePass(*this) {}

    ComputeSkinningArena::~ComputeSkinningArena() {
        Shutdown();
    }

    bool ComputeSkinningArena::HasActiveDispatches() const {
        return m_Prepared &&
               (!m_PendingDispatches.empty() ||
                (m_SplineDeformer && m_SplineDeformer->HasPendingDispatches()));
    }

    RenderPassResult ComputeSkinningArena::SkinningStagePass::Configure(const RenderPassContext&) {
        if (!m_Owner || !m_Owner->HasActiveDispatches()) {
            return { RenderPassStatus::Disabled, "ComputeSkinningArena: no opt-in skeletal Nanite dispatches" };
        }
        return {};
    }

    void ComputeSkinningArena::SkinningStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner || !m_Owner->HasActiveDispatches()) return;
        graph.AddPass(GetName(), {});
    }

    RenderPassResult ComputeSkinningArena::SkinningStagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->HasActiveDispatches() || !context.Graph) {
            return {};
        }
        auto& slot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        if (!slot.DeformedArenaBuffer.IsValid()) {
            return RenderPassResult::Failed("ComputeSkinningArena: invalid active arena buffer");
        }
        if (!context.Graph->RequirePassFeatures(GetName(), { BackendFeature::ComputeSkeletalNanite }) ||
            !context.Graph->DeclareBuffer(
                GetName(),
                slot.DeformedArenaBuffer.AcquireLease(),
                RHI::RHIAccess::ShaderResourceStorage,
                RenderGraph::Access::Write,
                false,
                "TransientDeformedArena") ||
            !context.Graph->DeclareBuffer(
                GetName(),
                slot.DispatchCBBuffer.AcquireLease(),
                RHI::RHIAccess::ConstantBuffer)) {
            return RenderPassResult::Failed("ComputeSkinningArena: failed declaring DeformedArenaBuffer UAV access");
        }
        if (m_Owner->m_ActivePaletteSRV &&
            !context.Graph->DeclareRead(GetName(), m_Owner->m_ActivePaletteSRV)) {
            return RenderPassResult::Failed("ComputeSkinningArena: failed declaring skin palette SRV");
        }
        if (m_Owner->m_ActiveMorphDeltaSRV &&
            !context.Graph->DeclareRead(GetName(), m_Owner->m_ActiveMorphDeltaSRV)) {
            return RenderPassResult::Failed("ComputeSkinningArena: failed declaring skin morph delta SRV");
        }
        if (m_Owner->m_ActiveMorphWeightsSRV &&
            !context.Graph->DeclareRead(GetName(), m_Owner->m_ActiveMorphWeightsSRV)) {
            return RenderPassResult::Failed("ComputeSkinningArena: failed declaring skin morph weights SRV");
        }
        if (m_Owner->m_ActiveSkinDrawConstantsCBV &&
            !context.Graph->DeclareRead(GetName(), m_Owner->m_ActiveSkinDrawConstantsCBV)) {
            return RenderPassResult::Failed("ComputeSkinningArena: failed declaring skin constants CBV");
        }
        if (m_Owner->m_SplineDeformer && m_Owner->m_SplineDeformer->HasPendingDispatches() &&
            !m_Owner->m_SplineDeformer->DeclareReads(*context.Graph, GetName(), m_Owner->m_ActiveSlot)) {
            return RenderPassResult::Failed("ComputeSkinningArena: failed declaring spline deform reads");
        }
        if (m_Owner->m_AnyMorphUsed && slot.MorphDataBuffer.IsValid()) {
            if (!context.Graph->DeclareBuffer(GetName(), slot.MorphDataBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
                return RenderPassResult::Failed("ComputeSkinningArena: failed declaring morph data SRV");
            }
        } else if (!m_Owner->m_PendingDispatches.empty() && m_Owner->m_DummyMorphBuffer.IsValid()) {
            if (!context.Graph->DeclareBuffer(GetName(), m_Owner->m_DummyMorphBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead)) {
                return RenderPassResult::Failed("ComputeSkinningArena: failed declaring dummy morph data SRV");
            }
        }
        for (const auto& pd : m_Owner->m_PendingDispatches) {
            if (!pd.SkinnedMesh) continue;
            if (!context.Graph->DeclareBuffer(
                    GetName(), pd.SkinnedMesh->AcquireVertexLease(), RHI::RHIAccess::ShaderResourceRead) ||
                !context.Graph->DeclareBuffer(
                    GetName(), pd.SkinnedMesh->AcquireClusterMetadataLease(), RHI::RHIAccess::ShaderResourceRead)) {
                return RenderPassResult::Failed("ComputeSkinningArena: failed declaring source skinned mesh SRVs");
            }
        }
        return {};
    }

    RenderPassResult ComputeSkinningArena::SkinningStagePass::Record(const RenderPassContext& context) {
        KITE_PROFILE_SCOPE("ComputeSkinningArena::Record");
        if (!m_Owner || !m_Owner->HasActiveDispatches() || !context.Commands) {
            return {};
        }
        if (context.Graph && !context.Graph->BeginPass(GetName(), *context.Commands)) {
            return RenderPassResult::Failed("ComputeSkinningArena: RenderGraph BeginPass failed: " + context.Graph->GetError());
        }
        if (!m_Owner->RecordComputeDispatches(*context.Commands)) {
            return RenderPassResult::Failed("ComputeSkinningArena: RecordComputeDispatches failed");
        }
        return {};
    }

    void ComputeSkinningArena::SkinningStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {}

    void ComputeSkinningArena::ReleaseTelemetryForSlot(FrameSlot& slot) {
        if (slot.ArenaCapacityBytes > 0ull) {
            const uint64_t dec = std::min(m_RegisteredTotalBytes, slot.ArenaCapacityBytes);
            if (dec > 0ull) {
                MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::TransientDeformedArena, dec);
                m_RegisteredTotalBytes -= dec;
            }
            slot.ArenaCapacityBytes = 0ull;
        }
    }

    bool ComputeSkinningArena::Init(RHI::RHIDevice& device, uint32_t budgetMB) {
        if (m_Initialized && m_Device == &device && m_DeviceEpoch == device.GetEpoch()) {
            return true;
        }
        Shutdown();

        m_Device = &device;
        m_DeviceEpoch = device.GetEpoch();
        const uint32_t clampedBudgetMB = std::clamp(budgetMB, 1u, 512u);
        m_Telemetry = {};
        m_Telemetry.BudgetBytes = static_cast<uint64_t>(clampedBudgetMB) * 1024ull * 1024ull;

        const auto policy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
        if (!device.CanCreateResources() || !policy.Supports(BackendFeature::ComputeSkeletalNanite)) {
            m_Diagnostic = "ComputeSkinningArena: ComputeSkeletalNanite unsupported on active device.";
            m_ComputeReady = false;
            m_Initialized = true;
            return true;
        }

        if (!CreatePipelines(device)) {
            Shutdown();
            return false;
        }
        const uint32_t zeroUint[8]{};
        if (!m_DummyMorphBuffer.Init(RHI::RHIBufferDesc::Structured(
                1u, 16u, false, RHI::RHIMemoryLocation::HostUpload, "ComputeSkinDummyMorph"), zeroUint) ||
            !m_DummyMorphDeltaBuffer.Init(RHI::RHIBufferDesc::Structured(
                1u, 32u, false, RHI::RHIMemoryLocation::HostUpload, "ComputeSkinDummyMorphDelta"), zeroUint) ||
            !m_DummyMorphWeightsBuffer.Init(RHI::RHIBufferDesc::Structured(
                1u, 16u, false, RHI::RHIMemoryLocation::HostUpload, "ComputeSkinDummyMorphWeights"), zeroUint)) {
            Shutdown();
            return false;
        }
        m_SplineDeformer = std::make_unique<GPUSplineClusterDeformer>();
        if (!m_SplineDeformer->Init(device)) {
            KITE_CORE_WARN("ComputeSkinningArena: GPUSplineClusterDeformer init failed ({0})", m_SplineDeformer->GetDiagnostic());
            m_SplineDeformer.reset();
        }

        // Initialize minimal 64 KB slot buffers & pools up front so SRVs are always valid on frame 0.
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!EnsureSlotBuffers(m_Slots[i], i, 65536ull, 16u)) {
                Shutdown();
                return false;
            }
        }

        m_ComputeReady = true;
        m_Initialized = true;
        m_Diagnostic.clear();
        return true;
    }

    void ComputeSkinningArena::Shutdown() {
        m_PendingDispatches.clear();
        m_Prepared = false;
        m_AnyMorphUsed = false;
        if (m_SplineDeformer) m_SplineDeformer.reset();
        m_DummyMorphWeightsBuffer.Shutdown();
        m_DummyMorphDeltaBuffer.Shutdown();
        m_DummyMorphBuffer.Shutdown();
        m_ActivePaletteSRV = nullptr;
        m_ActiveMorphDeltaSRV = nullptr;
        m_ActiveMorphWeightsSRV = nullptr;
        m_ActiveSkinDrawConstantsCBV = nullptr;

        for (auto& slot : m_Slots) {
            slot.Pool.Shutdown();
            slot.Space6Set = nullptr;
            slot.DispatchCBBuffer.Shutdown();
            slot.MorphDataBuffer.Shutdown();
            slot.DeformedArenaBuffer.Shutdown();
            ReleaseTelemetryForSlot(slot);
            slot.CBCapacitySlices = 0u;
            slot.MorphDataFloat4Capacity = 0u;
            slot.Completion = {};
            slot.InFlight = false;
        }

        if (m_RegisteredTotalBytes > 0ull) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::TransientDeformedArena, m_RegisteredTotalBytes);
            m_RegisteredTotalBytes = 0ull;
        }

        m_SkinVerticesPSO = nullptr;
        m_RefitClustersPSO = nullptr;
        m_RefitBVHInitPSO = nullptr;
        m_RefitBVHInternalPSO = nullptr;
        m_SkinVerticesCS = {};
        m_RefitClustersCS = {};
        m_RefitBVHInitCS = {};
        m_RefitBVHInternalCS = {};
        m_Layout.Shutdown();

        m_ActiveSlot = 0u;
        m_Telemetry = {};
        m_Device = nullptr;
        m_DeviceEpoch = 0ull;
        m_ComputeReady = false;
        m_Initialized = false;
    }

    bool ComputeSkinningArena::ReloadShaders(RHI::RHIDevice& device) {
        Shutdown();
        return Init(device);
    }

    bool ComputeSkinningArena::CreatePipelines(RHI::RHIDevice& device) {
        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;

        std::array<nri::RootDescriptorDesc, 2> rootCBs{};
        rootCBs[0] = { 0u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b0, space0 (ComputeSkinDispatchCB)
        rootCBs[1] = { 9u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b9, space0 (SkinnedDrawConstants)

        std::array<nri::DescriptorRangeDesc, 2> s2Ranges{};
        s2Ranges[0] = { 0u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
        s2Ranges[1] = { 3u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

        nri::DescriptorRangeDesc s6Range{ 0u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

        std::array<nri::DescriptorSetDesc, 2> sets{};
        sets[0] = { 2u, s2Ranges.data(), static_cast<uint32_t>(s2Ranges.size()), nri::DescriptorSetBits::NONE };
        sets[1] = { 6u, &s6Range, 1u, nri::DescriptorSetBits::NONE };

        nri::PipelineLayoutDesc pl{};
        pl.rootRegisterSpace = 0u;
        pl.rootDescriptors = rootCBs.data();
        pl.rootDescriptorNum = static_cast<uint32_t>(rootCBs.size());
        pl.descriptorSets = sets.data();
        pl.descriptorSetNum = static_cast<uint32_t>(sets.size());
        pl.shaderStages = cs;

        RHI::RHIAutoPipelineLayout autoCheck{};
        autoCheck.ShaderStages = cs;
        autoCheck.RootDescriptors.assign(rootCBs.begin(), rootCBs.end());
        for (const auto& ds : sets) {
            RHI::RHIAutoPipelineLayout::DescriptorSetStorage storage{};
            storage.RegisterSpace = ds.registerSpace;
            storage.Ranges.assign(ds.ranges, ds.ranges + ds.rangeNum);
            autoCheck.DescriptorSets.push_back(std::move(storage));
        }

        const auto val = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::ComputeSkeletalSkinning);
        if (!val.Valid || !m_Layout.Init(pl)) {
            m_Diagnostic = std::string("ComputeSkinningArena layout invalid: ") + val.Diagnostic;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VisBufferSkeletalSkin.hlsl", loaded, &loadErr)) {
            m_Diagnostic = "VisBufferSkeletalSkin.hlsl load failed: " + loadErr;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        auto compileEntry = [&](const char* entry, RHI::RHIShaderBytecode& outCode) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = loaded.Source;
            cd.SourcePath = loaded.VirtualPath;
            cd.IncludeDirs = loaded.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            const auto res = compiler.Compile(cd);
            if (!res.Success) {
                m_Diagnostic = std::string("VisBufferSkeletalSkin ") + entry + " compile failed: " + res.ErrorMessage;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
            outCode = std::move(res.Bytecode);
            return outCode.IsValid();
        };

        if (!compileEntry("CSSkinVertices", m_SkinVerticesCS) ||
            !compileEntry("CSRefitClusters", m_RefitClustersCS) ||
            !compileEntry("CSRefitBVHInitAndLeaves", m_RefitBVHInitCS) ||
            !compileEntry("CSRefitBVHInternal", m_RefitBVHInternalCS)) {
            return false;
        }

        auto createPSO = [&](const RHI::RHIShaderBytecode& code, nri::Pipeline*& outPSO) -> bool {
            RHI::RHIComputePipelineDesc pdesc{};
            pdesc.Layout = &m_Layout;
            pdesc.ComputeShader = code;
            outPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(pdesc);
            return outPSO != nullptr;
        };

        if (!createPSO(m_SkinVerticesCS, m_SkinVerticesPSO) ||
            !createPSO(m_RefitClustersCS, m_RefitClustersPSO) ||
            !createPSO(m_RefitBVHInitCS, m_RefitBVHInitPSO) ||
            !createPSO(m_RefitBVHInternalCS, m_RefitBVHInternalPSO)) {
            m_Diagnostic = "ComputeSkinningArena PSO creation failed.";
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        return true;
    }

    bool ComputeSkinningArena::EnsureSlotBuffers(FrameSlot& slot,
                                               size_t slotIdx,
                                               uint64_t requiredArenaBytes,
                                               uint32_t requiredCBSlices,
                                               uint32_t requiredMorphFloat4s) {
        const uint64_t targetArenaBytes = AlignUp(std::max<uint64_t>(requiredArenaBytes, 65536ull), kArenaAlignmentBytes);
        if (!slot.DeformedArenaBuffer.IsValid() || slot.ArenaCapacityBytes < targetArenaBytes) {
            uint64_t newCap = std::max<uint64_t>(65536ull, slot.ArenaCapacityBytes * 2ull);
            while (newCap < targetArenaBytes) {
                newCap *= 2ull;
            }
            RHI::RHIBuffer candidate;
            RHI::RHIBufferDesc bd{};
            bd.Size = newCap;
            bd.StructureStride = 0u;
            bd.Usage = RHI::RHIBufferUsage::Vertex |
                       RHI::RHIBufferUsage::Index |
                       RHI::RHIBufferUsage::ShaderResource |
                       RHI::RHIBufferUsage::ShaderResourceStorage;
            if (m_Device && m_Device->HasRayTracingInterface()) {
                bd.Usage |= RHI::RHIBufferUsage::AccelerationStructureBuildInput;
            }
            bd.MemoryLocation = RHI::RHIMemoryLocation::Device;
            bd.ByteAddress = true;
            bd.DebugName = "TransientDeformedArena_Slot" + std::to_string(slotIdx);
            if (!candidate.Init(bd)) {
                return false;
            }
            ReleaseTelemetryForSlot(slot);
            slot.DeformedArenaBuffer = std::move(candidate);
            slot.ArenaCapacityBytes = newCap;
            m_RegisteredTotalBytes += newCap;
            MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::TransientDeformedArena, newCap);
        }

        const uint32_t targetSlices = std::max<uint32_t>(16u, requiredCBSlices);
        if (!slot.DispatchCBBuffer.IsValid() || slot.CBCapacitySlices < targetSlices) {
            uint32_t newSlices = std::max<uint32_t>(16u, slot.CBCapacitySlices * 2u);
            while (newSlices < targetSlices) {
                newSlices *= 2u;
            }
            RHI::RHIBuffer cbCandidate;
            RHI::RHIBufferDesc cbDesc = RHI::RHIBufferDesc::DynamicConstantPool(
                newSlices, 256u, RHI::RHIMemoryLocation::HostUpload,
                "ComputeSkinDispatchCB_Slot" + std::to_string(slotIdx));
            if (!cbCandidate.Init(cbDesc)) {
                return false;
            }
            slot.DispatchCBBuffer = std::move(cbCandidate);
            slot.CBCapacitySlices = newSlices;
        }

        if (requiredMorphFloat4s > 0u && (!slot.MorphDataBuffer.IsValid() || slot.MorphDataFloat4Capacity < requiredMorphFloat4s)) {
            uint32_t newCap = std::max<uint32_t>(256u, slot.MorphDataFloat4Capacity * 2u);
            while (newCap < requiredMorphFloat4s) newCap *= 2u;
            RHI::RHIBuffer morphCandidate;
            if (!morphCandidate.Init(RHI::RHIBufferDesc::Structured(
                    newCap, 16u, false, RHI::RHIMemoryLocation::HostUpload,
                    "ComputeSkinMorphData_Slot" + std::to_string(slotIdx)))) {
                return false;
            }
            slot.MorphDataBuffer = std::move(morphCandidate);
            slot.MorphDataFloat4Capacity = newCap;
        }

        const uint32_t neededSets = std::max<uint32_t>(64u, targetSlices + 4u);
        if (!slot.Pool.IsValid() || slot.Pool.GetDesc().MaxDescriptorSets < neededSets) {
            RHI::RHIDescriptorPoolDesc poolDesc{};
            poolDesc.MaxDescriptorSets = neededSets * 2u;
            poolDesc.MaxStructuredBuffers = neededSets * 6u + 8u;
            poolDesc.MaxStorageStructuredBuffers = neededSets * 2u;
            poolDesc.DebugName = "ComputeSkinningPool_Slot" + std::to_string(slotIdx);
            if (!slot.Pool.Init(poolDesc)) {
                return false;
            }
            slot.Space6Set = slot.Pool.AllocateDescriptorSet(m_Layout, 1u);
            if (!slot.Space6Set) {
                return false;
            }
        } else {
            slot.Pool.Reset();
            slot.Space6Set = slot.Pool.AllocateDescriptorSet(m_Layout, 1u);
            if (!slot.Space6Set) {
                return false;
            }
        }

        return true;
    }

    bool ComputeSkinningArena::AcquireIdleSlot(size_t& outSlotIdx) {
        if (!m_Device || !m_Device->IsNativeReady()) return false;
        m_Device->PollCompletedSubmissions();

        for (size_t offset = 0u; offset < FrameSlotCount; ++offset) {
            const size_t idx = (m_ActiveSlot + offset) % FrameSlotCount;
            auto& slot = m_Slots[idx];
            if (!slot.InFlight || !slot.Completion || m_Device->IsCompleted(slot.Completion)) {
                slot.InFlight = false;
                outSlotIdx = idx;
                return true;
            }
        }

        const size_t oldest = m_ActiveSlot % FrameSlotCount;
        if (m_Slots[oldest].Completion && !m_Device->WaitForCompletion(m_Slots[oldest].Completion)) {
            return false;
        }
        m_Slots[oldest].InFlight = false;
        outSlotIdx = oldest;
        return true;
    }

    void ComputeSkinningArena::ClearPreparedFrame() {
        m_PendingDispatches.clear();
        if (m_SplineDeformer) m_SplineDeformer->ClearFrame();
        m_AnyMorphUsed = false;
        m_Prepared = false;
        m_ActivePaletteSRV = nullptr;
        m_ActiveMorphDeltaSRV = nullptr;
        m_ActiveMorphWeightsSRV = nullptr;
        m_ActiveSkinDrawConstantsCBV = nullptr;
    }

    bool ComputeSkinningArena::PrepareFrame(
        const RenderWorld& world,
        std::span<const RHI::RHISkinPaletteAllocation> paletteAllocations,
        nri::Descriptor* paletteSRV,
        nri::Descriptor* skinDrawConstantsCBV,
        uint32_t budgetMB,
        ComputeSkinningFrameSlice& outSlice,
        VirtualShadowMapManager* optionalVSM,
        std::span<const glm::mat4> prevWorldOverrides,
        std::span<const uint8_t> hasMotionOverrides,
        UnifiedGeometryArena* geometryArena,
        RHI::RHICommandBuffer* uploadCmd,
        nri::Descriptor* morphDeltaArenaSRV,
        nri::Descriptor* morphActiveWeightsSRV) {

        outSlice = {};
        outSlice.SkinAllocations.resize(world.Skins.size());
        ClearPreparedFrame();

        if (!m_Initialized || !m_ComputeReady || !m_Device) {
            return false;
        }

        const uint32_t clampedBudgetMB = std::clamp(budgetMB, 1u, 512u);
        const uint64_t totalBudgetBytes = static_cast<uint64_t>(clampedBudgetMB) * 1024ull * 1024ull;
        const uint64_t maxSlotBytes = AlignUp(
            std::max<uint64_t>(256ull * 1024ull, totalBudgetBytes / FrameSlotCount),
            kArenaAlignmentBytes);

        size_t slotIdx = 0u;
        if (!AcquireIdleSlot(slotIdx)) {
            return false;
        }
        m_ActiveSlot = slotIdx;
        FrameSlot& slot = m_Slots[slotIdx];

        struct PlannedSkin {
            uint32_t SkinIndex = 0u;
            std::shared_ptr<const RHI::RHISkinnedMeshView> View;
            SkeletalClusterGPUHeader Header{};
            uint32_t VertByteOffset = 0u;
            uint32_t PrevPosByteOffset = 0u;
            uint32_t CBVHByteOffset = 0u;
            uint32_t DAGNodesByteOffset = 0u;
            uint32_t BVHNodesByteOffset = 0u;
            uint32_t ClusterIndicesByteOffset = 0u;
            uint32_t IndicesByteOffset = 0u;
            uint32_t ParentErrorsByteOffset = 0u;
            uint32_t TotalCBVHBytes = 0u;
            uint32_t SkinDrawCBOffsetBytes = 0u;
            uint32_t MorphTargetCount = 0u;
            uint32_t MorphDataFloat4Offset = 0u;
            uint32_t MorphFlags = 0u;
        };

        std::vector<PlannedSkin> planned;
        std::vector<glm::vec4> morphUploadVecs;
        planned.reserve(world.Skins.size());
        uint64_t cursorBytes = 0ull;
        uint32_t fallbackCount = 0u;
        uint32_t totalVertices = 0u;
        uint32_t totalClusters = 0u;

        for (size_t skinIdx = 0u; skinIdx < world.Skins.size(); ++skinIdx) {
            const auto& skin = world.Skins[skinIdx];
            if (!skin.Visible || !skin.EnableNaniteDeformation) {
                continue;
            }
            if (skinIdx >= paletteAllocations.size() || !paletteAllocations[skinIdx].Valid ||
                !paletteSRV || !skinDrawConstantsCBV) {
                ++fallbackCount;
                continue;
            }
            const auto& meshView = skin.NativeView;
            if (!meshView || !meshView->IsValid() || !meshView->HasClusterMetadata() ||
                !meshView->GetSourceVertexSRV() || !meshView->GetClusterMetadataSRV()) {
                ++fallbackCount;
                continue;
            }

            SkeletalClusterGPUHeader scluHdr{};
            static_assert(sizeof(SkeletalClusterGPUHeader) == 80u);
            std::memcpy(&scluHdr, meshView->GetClusterHeaderWords().data(), sizeof(scluHdr));
            if (scluHdr.Magic != kSkeletalClusterGPUMagic ||
                scluHdr.Version != kSkeletalClusterSchemaVersion ||
                scluHdr.ClusterCount == 0u ||
                scluHdr.BVHNodeCount == 0u ||
                scluHdr.BVHClusterIndexCount == 0u ||
                scluHdr.LocalTriangleByteCount == 0u) {
                ++fallbackCount;
                continue;
            }

            const uint64_t vertBytes = AlignUp(static_cast<uint64_t>(scluHdr.SourceVertexCount) * 64ull, kArenaAlignmentBytes);
            const uint64_t prevPosBytes = AlignUp(static_cast<uint64_t>(scluHdr.SourceVertexCount) * 16ull, kArenaAlignmentBytes);

            const uint64_t cbvhHeaderBytes = 64ull;
            const uint64_t bvhNodesOff = cbvhHeaderBytes;
            const uint64_t bvhNodesBytes = AlignUp(static_cast<uint64_t>(scluHdr.BVHNodeCount) * 256ull, kArenaAlignmentBytes);
            const uint64_t clusterIndicesOff = bvhNodesOff + bvhNodesBytes;
            const uint64_t clusterIndicesBytes = AlignUp(static_cast<uint64_t>(scluHdr.BVHClusterIndexCount) * 4ull, 16ull);
            const uint64_t dagNodesOff = clusterIndicesOff + clusterIndicesBytes;
            const uint64_t dagNodesBytes = AlignUp(static_cast<uint64_t>(scluHdr.ClusterCount) * 96ull, 16ull);
            const uint64_t parentErrOff = dagNodesOff + dagNodesBytes;
            const uint64_t parentErrBytes = AlignUp(static_cast<uint64_t>(scluHdr.ClusterCount) * 4ull, 16ull);
            const uint64_t indicesOff = parentErrOff + parentErrBytes;
            const uint64_t indicesBytes = AlignUp(static_cast<uint64_t>(scluHdr.LocalTriangleByteCount) * 4ull, kArenaAlignmentBytes);
            const uint64_t cbvhTotalBytes = AlignUp(indicesOff + indicesBytes, kArenaAlignmentBytes);

            const uint64_t skinTotalBytes = vertBytes + prevPosBytes + cbvhTotalBytes;
            if (cursorBytes + skinTotalBytes > maxSlotBytes ||
                cursorBytes + skinTotalBytes > static_cast<uint64_t>(UINT32_MAX)) {
                ++fallbackCount;
                continue;
            }

            PlannedSkin ps{};
            ps.SkinIndex = static_cast<uint32_t>(skinIdx);
            ps.View = meshView;
            ps.Header = scluHdr;
            ps.VertByteOffset = static_cast<uint32_t>(cursorBytes);
            ps.PrevPosByteOffset = static_cast<uint32_t>(cursorBytes + vertBytes);
            ps.CBVHByteOffset = static_cast<uint32_t>(cursorBytes + vertBytes + prevPosBytes);
            ps.BVHNodesByteOffset = static_cast<uint32_t>(bvhNodesOff);
            ps.ClusterIndicesByteOffset = static_cast<uint32_t>(clusterIndicesOff);
            ps.DAGNodesByteOffset = static_cast<uint32_t>(dagNodesOff);
            ps.ParentErrorsByteOffset = static_cast<uint32_t>(parentErrOff);
            ps.IndicesByteOffset = static_cast<uint32_t>(indicesOff);
            ps.TotalCBVHBytes = static_cast<uint32_t>(cbvhTotalBytes);
            ps.SkinDrawCBOffsetBytes = paletteAllocations[skinIdx].DrawCBOffsetBytes;
            if (skin.MorphTargetCount > 0u && skin.MorphTargetDeltas &&
                skin.MorphTargetDeltas->size() >= static_cast<size_t>(skin.MorphTargetCount) * scluHdr.SourceVertexCount * 2u) {
                const uint32_t mCnt = skin.MorphTargetCount;
                const uint32_t wVecs = (mCnt + 3u) >> 2u;
                ps.MorphTargetCount = mCnt;
                ps.MorphDataFloat4Offset = static_cast<uint32_t>(morphUploadVecs.size());
                const bool hasPrevMorph = skin.PrevMorphWeights.size() >= mCnt;
                ps.MorphFlags = hasPrevMorph ? 1u : 0u;
                morphUploadVecs.resize(morphUploadVecs.size() + static_cast<size_t>(wVecs) * 2u, glm::vec4(0.0f));
                for (uint32_t t = 0u; t < mCnt; ++t) {
                    const float cw = (t < skin.MorphWeights.size()) ? skin.MorphWeights[t] : 0.0f;
                    const float pw = hasPrevMorph ? skin.PrevMorphWeights[t] : cw;
                    morphUploadVecs[ps.MorphDataFloat4Offset + (t >> 2u)][t & 3u] = cw;
                    morphUploadVecs[ps.MorphDataFloat4Offset + wVecs + (t >> 2u)][t & 3u] = pw;
                }
                const size_t deltaCount = static_cast<size_t>(mCnt) * scluHdr.SourceVertexCount * 2u;
                morphUploadVecs.insert(morphUploadVecs.end(),
                                       skin.MorphTargetDeltas->begin(),
                                       skin.MorphTargetDeltas->begin() + deltaCount);
            }
            planned.push_back(std::move(ps));

            cursorBytes += skinTotalBytes;
            totalVertices += scluHdr.SourceVertexCount;
            totalClusters += scluHdr.ClusterCount;
        }

        const uint64_t splineEstBytes = (m_SplineDeformer && m_SplineDeformer->IsReady())
            ? m_SplineDeformer->EstimateRequiredArenaBytes(world)
            : 0ull;
        if (planned.empty() && splineEstBytes == 0ull) {
            m_Telemetry = {};
            m_Telemetry.BudgetBytes = totalBudgetBytes;
            m_Telemetry.CapacityBytes = slot.ArenaCapacityBytes;
            m_Telemetry.FallbackToSpace6Count = fallbackCount;
            outSlice.DeformedArenaBuffer = slot.DeformedArenaBuffer.IsValid() ? &slot.DeformedArenaBuffer : nullptr;
            outSlice.DeformedArenaLease = slot.DeformedArenaBuffer.AcquireLease();
            outSlice.CapacityBytes = slot.ArenaCapacityBytes;
            return true;
        }

        const uint32_t requiredCBSlices = std::max<uint32_t>(1u, static_cast<uint32_t>(planned.size()) * 2u);
        if (!EnsureSlotBuffers(slot, slotIdx,
                               std::min<uint64_t>(cursorBytes + splineEstBytes, maxSlotBytes),
                               requiredCBSlices,
                               static_cast<uint32_t>(morphUploadVecs.size()))) {
            return false;
        }
        if (!planned.empty()) {
            nri::Descriptor* resolvedMorphDeltaSRV =
                morphDeltaArenaSRV ? morphDeltaArenaSRV : m_DummyMorphDeltaBuffer.GetSRV();
            nri::Descriptor* resolvedMorphWeightsSRV =
                morphActiveWeightsSRV ? morphActiveWeightsSRV : m_DummyMorphWeightsBuffer.GetSRV();
            if (!resolvedMorphDeltaSRV || !resolvedMorphWeightsSRV ||
                !slot.Pool.UpdateStructuredBuffer(slot.Space6Set, 0u, 0u, paletteSRV) ||
                !slot.Pool.UpdateStructuredBuffer(slot.Space6Set, 0u, 1u, resolvedMorphDeltaSRV) ||
                !slot.Pool.UpdateStructuredBuffer(slot.Space6Set, 0u, 2u, resolvedMorphWeightsSRV)) {
                return false;
            }
            m_ActiveMorphDeltaSRV = resolvedMorphDeltaSRV;
            m_ActiveMorphWeightsSRV = resolvedMorphWeightsSRV;
        }
        if (!morphUploadVecs.empty()) {
            if (!slot.MorphDataBuffer.UpdateData(
                    morphUploadVecs.data(),
                    static_cast<uint64_t>(morphUploadVecs.size()) * 16ull, 0ull)) {
                return false;
            }
            m_AnyMorphUsed = true;
        }

        std::vector<uint8_t> cbBytes(static_cast<size_t>(requiredCBSlices) * 256ull, 0u);
        for (size_t pi = 0u; pi < planned.size(); ++pi) {
            const auto& ps = planned[pi];
            const uint32_t skinIdx = ps.SkinIndex;
            const auto& skin = world.Skins[skinIdx];

            const uint32_t propSliceOff = static_cast<uint32_t>(pi * 2u * 256u);
            const uint32_t finSliceOff = static_cast<uint32_t>((pi * 2u + 1u) * 256u);

            DispatchCBData cb{};
            cb.VertexCount = ps.Header.SourceVertexCount;
            cb.ClusterCount = ps.Header.ClusterCount;
            cb.BVHNodeCount = ps.Header.BVHNodeCount;
            cb.BVHClusterIndexCount = ps.Header.BVHClusterIndexCount;
            cb.VertByteOffset = ps.VertByteOffset;
            cb.PrevPosByteOffset = ps.PrevPosByteOffset;
            cb.CBVHByteOffset = ps.CBVHByteOffset;
            cb.DAGNodesByteOffset = ps.DAGNodesByteOffset;
            cb.BVHNodesByteOffset = ps.BVHNodesByteOffset;
            cb.ClusterIndicesByteOffset = ps.ClusterIndicesByteOffset;
            cb.IndicesByteOffset = ps.IndicesByteOffset;
            cb.ParentErrorsByteOffset = ps.ParentErrorsByteOffset;
            cb.TotalCBVHBytes = ps.TotalCBVHBytes;
            cb.RootBVHNodeIndex = ps.Header.RootBVHNodeIndex;
            cb.MaxBVHDepth = ps.Header.MaxBVHDepth;
            cb.PassFlags = 0u;
            cb.SCLUDescriptorsOff = ps.Header.DescriptorsByteOffset;
            cb.SCLUVertIndicesOff = ps.Header.VertexIndicesByteOffset;
            cb.SCLULocalTrisOff = ps.Header.LocalTrianglesByteOffset;
            cb.SCLUActiveBonesOff = ps.Header.ActiveBonesByteOffset;
            cb.SCLUBVHNodesOff = ps.Header.BVHNodesByteOffset;
            cb.SCLUBVHClusterIndicesOff = ps.Header.BVHClusterIndicesByteOffset;
            cb.TotalExpandedIndices = ps.Header.LocalTriangleByteCount;
            cb.MorphTargetCount = ps.MorphTargetCount;
            cb.MorphDataFloat4Offset = ps.MorphDataFloat4Offset;
            cb.MorphFlags = ps.MorphFlags;
            std::memcpy(cbBytes.data() + propSliceOff, &cb, sizeof(cb));

            cb.PassFlags = 1u;
            std::memcpy(cbBytes.data() + finSliceOff, &cb, sizeof(cb));

            nri::DescriptorSet* s2Set = slot.Pool.AllocateDescriptorSet(m_Layout, 0u);
            nri::Descriptor* morphSRV = m_AnyMorphUsed ? slot.MorphDataBuffer.GetSRV() : m_DummyMorphBuffer.GetSRV();
            if (!s2Set ||
                !slot.Pool.UpdateStructuredBuffer(s2Set, 0u, 0u, ps.View->GetSourceVertexSRV()) ||
                !slot.Pool.UpdateStructuredBuffer(s2Set, 0u, 1u, ps.View->GetClusterMetadataSRV()) ||
                !slot.Pool.UpdateStructuredBuffer(s2Set, 0u, 2u, morphSRV) ||
                !slot.Pool.UpdateStructuredBuffer(s2Set, 1u, 0u, slot.DeformedArenaBuffer.GetUAV())) {
                return false;
            }

            PendingSkinDispatch pd{};
            pd.SkinnedMesh = ps.View;
            pd.VertexCount = ps.Header.SourceVertexCount;
            pd.ClusterCount = ps.Header.ClusterCount;
            pd.BVHNodeCount = ps.Header.BVHNodeCount;
            pd.BVHClusterIndexCount = ps.Header.BVHClusterIndexCount;
            pd.MaxBVHDepth = ps.Header.MaxBVHDepth;
            pd.SkinDrawCBOffsetBytes = ps.SkinDrawCBOffsetBytes;
            pd.PropagateCBSliceOffset = propSliceOff;
            pd.FinalizeCBSliceOffset = finSliceOff;
            pd.Space2Set = s2Set;
            m_PendingDispatches.push_back(std::move(pd));

            glm::vec3 defLocalMin(0.0f), defLocalMax(0.0f);
            ComputeConservativeLocalBoundsFromPalette(
                ps.View->GetBoundingMin(),
                ps.View->GetBoundingMax(),
                skin.CurrPalette,
                skin.SkinningMode != 0u,
                defLocalMin,
                defLocalMax);
            defLocalMin -= skin.MorphMaxAbsLocalDelta;
            defLocalMax += skin.MorphMaxAbsLocalDelta;
            glm::vec3 defWorldMin(0.0f), defWorldMax(0.0f);
            TransformAABB(defLocalMin, defLocalMax, skin.WorldTransform, defWorldMin, defWorldMax);
            if (skin.HasValidBounds) {
                defWorldMin = glm::min(defWorldMin, skin.WorldBoundsMin);
                defWorldMax = glm::max(defWorldMax, skin.WorldBoundsMax);
            }
            if (optionalVSM) {
                optionalVSM->SetDeformedCasterBounds(
                    VSMPageCache::MakeSkinCasterKey(skin, skinIdx),
                    defWorldMin,
                    defWorldMax);
            }

            const bool hasMotionOverride = (skinIdx < hasMotionOverrides.size()) && (hasMotionOverrides[skinIdx] != 0u);
            const bool hasMotion = hasMotionOverride || skin.HasMotionHistory;
            const glm::mat4 prevWorld = (skinIdx < prevWorldOverrides.size() && hasMotionOverride)
                ? prevWorldOverrides[skinIdx]
                : (skin.HasMotionHistory ? skin.PrevWorldTransform : skin.WorldTransform);

            auto& alloc = outSlice.SkinAllocations[skinIdx];
            alloc.SkinIndex = skinIdx;
            alloc.VertexByteOffset = ps.VertByteOffset;
            alloc.PrevPosByteOffset = ps.PrevPosByteOffset;
            alloc.CBVHByteOffset = ps.CBVHByteOffset;
            alloc.CBVHByteSize = ps.TotalCBVHBytes;
            alloc.IndicesByteOffset = ps.CBVHByteOffset + ps.IndicesByteOffset;
            alloc.TotalIndexCount = ps.Header.LocalTriangleByteCount;
            alloc.VertexCount = ps.Header.SourceVertexCount;
            alloc.ClusterCount = ps.Header.ClusterCount;
            alloc.ConservativeLocalMin = defLocalMin;
            alloc.ConservativeLocalMax = defLocalMax;
            alloc.ConservativeWorldMin = defWorldMin;
            alloc.ConservativeWorldMax = defWorldMax;
            alloc.PrevWorldTransform = prevWorld;
            alloc.HasMotionHistory = hasMotion;
            alloc.Valid = true;
        }

        if (m_SplineDeformer && m_SplineDeformer->IsReady()) {
            const uint64_t capClamp = std::min<uint64_t>(slot.ArenaCapacityBytes, maxSlotBytes);
            if (!m_SplineDeformer->PrepareFrame(
                    slotIdx, world, geometryArena, uploadCmd,
                    slot.DeformedArenaBuffer, cursorBytes, capClamp,
                    outSlice, totalVertices, totalClusters)) {
                ClearPreparedFrame();
                m_Diagnostic = m_SplineDeformer->GetDiagnostic();
                return false;
            }
        }

        if (!planned.empty() && !slot.DispatchCBBuffer.UpdateData(cbBytes.data(), cbBytes.size(), 0ull)) {
            ClearPreparedFrame();
            return false;
        }

        m_ActivePaletteSRV = paletteSRV;
        m_ActiveSkinDrawConstantsCBV = skinDrawConstantsCBV;
        m_Prepared = (!m_PendingDispatches.empty() || (m_SplineDeformer && m_SplineDeformer->HasPendingDispatches()));

        outSlice.DeformedArenaBuffer = &slot.DeformedArenaBuffer;
        outSlice.DeformedArenaLease = slot.DeformedArenaBuffer.AcquireLease();
        outSlice.UsedBytes = cursorBytes;
        outSlice.CapacityBytes = slot.ArenaCapacityBytes;
        outSlice.ActiveSkinCount = static_cast<uint32_t>(planned.size());
        outSlice.TotalDeformedVertices = totalVertices;
        outSlice.TotalDeformedClusters = totalClusters;

        m_Telemetry.ActiveSkinCount = outSlice.ActiveSkinCount;
        m_Telemetry.DeformedVertexCount = totalVertices;
        m_Telemetry.DeformedClusterCount = totalClusters;
        m_Telemetry.FallbackToSpace6Count = fallbackCount;
        m_Telemetry.UsedBytes = cursorBytes;
        m_Telemetry.CapacityBytes = slot.ArenaCapacityBytes;
        m_Telemetry.BudgetBytes = totalBudgetBytes;
        return true;
    }

    bool ComputeSkinningArena::RecordComputeDispatches(RHI::RHICommandBuffer& commands, uint32_t* outDispatchCount) {
        if (!m_Initialized || !m_ComputeReady || !m_Prepared || !commands.IsRecording()) {
            return false;
        }
        const bool hasSplines = m_SplineDeformer && m_SplineDeformer->HasPendingDispatches();
        if (m_PendingDispatches.empty() && !hasSplines) {
            return true;
        }

        auto& slot = m_Slots[m_ActiveSlot];
        nri::Buffer* arenaNative = slot.DeformedArenaBuffer.GetNative();
        if (!arenaNative) return false;
        commands.KeepAlive(slot.DeformedArenaBuffer.AcquireLease());

        if (!m_Device->GetResources().HasAccessValidator(commands.GetNative())) {
            commands.TransitionBuffer(
                arenaNative,
                RHI::RHIAccess::None,
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIPipelineStage::None,
                RHI::RHIPipelineStage::ComputeShader);
        }

        uint32_t dispatchCount = 0u;
        auto barrierUAV = [&]() {
            commands.TransitionBuffer(
                arenaNative,
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIPipelineStage::ComputeShader,
                RHI::RHIPipelineStage::ComputeShader);
        };

        if (!m_PendingDispatches.empty()) {
            auto* poolNative = slot.Pool.GetNative();
            if (!poolNative || !slot.Space6Set || !m_ActiveSkinDrawConstantsCBV || !slot.DispatchCBBuffer.GetCBV()) {
                return false;
            }
            commands.KeepAlive(slot.Pool.AcquireLease());
            commands.KeepAlive(slot.DispatchCBBuffer.AcquireLease());
            if (m_AnyMorphUsed && slot.MorphDataBuffer.IsValid()) {
                commands.KeepAlive(slot.MorphDataBuffer.AcquireLease());
            } else {
                commands.KeepAlive(m_DummyMorphBuffer.AcquireLease());
            }
            if (m_ActivePaletteSRV) {
                commands.KeepAlive(m_Device->GetResources().AcquireNative(m_ActivePaletteSRV));
            }

            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
            slot.Pool.Bind(commands.GetNative());
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space6Set, nri::BindPoint::COMPUTE);

            for (const auto& pd : m_PendingDispatches) {
                if (!pd.SkinnedMesh || !pd.Space2Set) continue;
                commands.KeepAlive(pd.SkinnedMesh->AcquireVertexLease());
                commands.KeepAlive(pd.SkinnedMesh->AcquireClusterMetadataLease());

                RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, pd.Space2Set, nri::BindPoint::COMPUTE);
                commands.SetRootDescriptor(0u, slot.DispatchCBBuffer.GetCBV(), pd.PropagateCBSliceOffset, nri::BindPoint::COMPUTE);
                commands.SetRootDescriptor(1u, m_ActiveSkinDrawConstantsCBV, pd.SkinDrawCBOffsetBytes, nri::BindPoint::COMPUTE);

                commands.SetPipeline(m_SkinVerticesPSO);
                commands.Dispatch((pd.VertexCount + 63u) / 64u, 1u, 1u);
                ++dispatchCount;
                barrierUAV();

                commands.SetPipeline(m_RefitClustersPSO);
                commands.Dispatch(pd.ClusterCount, 1u, 1u);
                ++dispatchCount;
                barrierUAV();

                const uint32_t initCount = std::max(pd.BVHNodeCount, pd.BVHClusterIndexCount);
                commands.SetPipeline(m_RefitBVHInitPSO);
                commands.Dispatch((initCount + 63u) / 64u, 1u, 1u);
                ++dispatchCount;
                barrierUAV();

                const uint32_t bvhGroups = (pd.BVHNodeCount + 63u) / 64u;
                const uint32_t levels = std::min<uint32_t>(pd.MaxBVHDepth + 1u, 12u);
                commands.SetPipeline(m_RefitBVHInternalPSO);
                for (uint32_t lvl = 0u; lvl < levels; ++lvl) {
                    commands.Dispatch(bvhGroups, 1u, 1u);
                    ++dispatchCount;
                    barrierUAV();
                }

                commands.SetRootDescriptor(0u, slot.DispatchCBBuffer.GetCBV(), pd.FinalizeCBSliceOffset, nri::BindPoint::COMPUTE);
                commands.Dispatch(bvhGroups, 1u, 1u);
                ++dispatchCount;
            }
        }
        if (hasSplines) {
            if (!m_PendingDispatches.empty()) barrierUAV();
            if (!m_SplineDeformer->RecordDispatches(commands, m_ActiveSlot, slot.DeformedArenaBuffer, &dispatchCount)) return false;
        }
        if (outDispatchCount) *outDispatchCount += dispatchCount;
        return true;
    }

    void ComputeSkinningArena::MarkSlotSubmitted(RHI::RHICompletionToken completion) {
        if (!m_Initialized || m_ActiveSlot >= m_Slots.size()) return;
        m_Slots[m_ActiveSlot].Completion = completion;
        m_Slots[m_ActiveSlot].InFlight = true;
    }

    bool ComputeSkinningArena::ReadbackDeformedSliceForTest(
        uint64_t byteOffset, uint64_t byteSize, std::vector<uint8_t>& outBytes) const {
        outBytes.clear();
        if (!m_Initialized || !m_Device || byteSize == 0ull || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        if (!slot.DeformedArenaBuffer.IsValid() || byteOffset + byteSize > slot.DeformedArenaBuffer.GetSize()) return false;
        if (!m_Device->WaitIdle()) return false;

        RHI::RHIBuffer readback;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = byteSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "ComputeSkinningTestReadback";
        RHI::RHICommandBuffer cmd;
        if (!readback.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;

        cmd.TransitionBuffer(
            slot.DeformedArenaBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIAccess::CopySource, RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::Copy);
        cmd.CopyBuffer(*readback.GetNative(), 0ull, *slot.DeformedArenaBuffer.GetNative(), byteOffset, byteSize);
        cmd.TransitionBuffer(
            slot.DeformedArenaBuffer.GetNative(), RHI::RHIAccess::CopySource,
            RHI::RHIAccess::ShaderResourceStorage, RHI::RHIPipelineStage::Copy, RHI::RHIPipelineStage::ComputeShader);
        if (!cmd.End() || !cmd.Submit() || !m_Device->WaitIdle()) return false;

        void* mapped = readback.Map();
        if (!mapped) return false;
        outBytes.resize(static_cast<size_t>(byteSize));
        std::memcpy(outBytes.data(), mapped, static_cast<size_t>(byteSize));
        readback.Unmap();
        return true;
    }

} // namespace Kite
