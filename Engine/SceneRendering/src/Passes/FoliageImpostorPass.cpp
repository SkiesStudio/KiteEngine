#include <Kite/FoliageImpostorPass.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Kite {

namespace {

    constexpr uint32_t kInitialImpostorCapacity = 16384u;
    constexpr uint32_t kMaxImpostorCapacity = 131072u;
    constexpr uint32_t kImpostorSetBudget = 128u;

    struct alignas(16) FoliageImpostorPushConstants {
        glm::mat4 ViewProj{ 1.0f };
        glm::vec4 CameraPosAndPacked{ 0.0f };
        glm::vec4 SunDirAndIntensity{ 0.0f, 1.0f, 0.0f, 3.0f };
        glm::vec4 SunColorAndAmbient{ 1.0f, 0.98f, 0.94f, 0.25f };
        glm::vec4 FadeAndParams{ 200.0f, 250.0f, 8.0f, 2.5f };
    };
    static_assert(sizeof(FoliageImpostorPushConstants) == 128);

    float ComputeSeedRandom01(uint32_t seed) noexcept {
        uint32_t h = seed * 0x9E3779B1u;
        h ^= h >> 16u;
        h *= 0x85EBCA6Bu;
        h ^= h >> 13u;
        return static_cast<float>(h & 0xFFFFu) * (1.0f / 65535.0f);
    }

    float PackUintAsFloatBits(uint32_t v) noexcept {
        float f = 0.0f;
        std::memcpy(&f, &v, sizeof(f));
        return f;
    }

    uint64_t MakePipelineKey(std::span<const nri::Format> colorFormats,
                             nri::Format depthFormat,
                             uint8_t sampleCount,
                             bool reversedZ) noexcept {
        uint64_t h = 14695981039346656037ull;
        auto mix = [&](uint64_t v) {
            h ^= v;
            h *= 1099511628211ull;
        };
        mix(colorFormats.size());
        for (nri::Format fmt : colorFormats) {
            mix(static_cast<uint64_t>(fmt));
        }
        mix(static_cast<uint64_t>(depthFormat));
        mix(sampleCount);
        mix(reversedZ ? 1ull : 0ull);
        return h;
    }

    bool BatchHasValidImpostor(const RenderInstancedBatch& batch) noexcept {
        return batch.Visible &&
               batch.Instances &&
               !batch.Instances->empty() &&
               batch.ImpostorAlbedoTexture && batch.ImpostorAlbedoTexture->IsValid() &&
               batch.ImpostorNormalTexture && batch.ImpostorNormalTexture->IsValid() &&
               batch.ImpostorDepthTexture && batch.ImpostorDepthTexture->IsValid();
    }

    bool IsInstanceBitVisible(const RenderInstancedBatch& batch, size_t idx) noexcept {
        if (batch.VisibilityBitmask.empty()) return true;
        const size_t word = idx / 64u;
        if (word >= batch.VisibilityBitmask.size()) return true;
        return (batch.VisibilityBitmask[word] & (1ull << (idx % 64u))) != 0ull;
    }

} // namespace

FoliageImpostorPass::FoliageImpostorPass() = default;
FoliageImpostorPass::~FoliageImpostorPass() {
    Shutdown();
}

bool FoliageImpostorPass::Init(RHI::RHIDevice& device) {
    Shutdown();
    m_Device = &device;
    if (!device.CanCreateResources()) {
        return false;
    }

    auto& compiler = RHI::RHIShaderCompiler::Get();
    const bool didInitCompiler = !compiler.IsInitialized();
    if (didInitCompiler && !compiler.Init()) {
        Shutdown();
        return false;
    }

    RHI::LoadedShaderSource loaded;
    std::string loadErr;
    if (!RHI::RHIShaderLibrary::Get().LoadShader("FoliageImpostorPass.hlsl", loaded, &loadErr)) {
        if (didInitCompiler) compiler.Shutdown();
        Shutdown();
        return false;
    }

    const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
        ? RHI::RHIShaderFormat::SPIRV
        : RHI::RHIShaderFormat::DXIL;
    auto compileEntry = [&](const char* entry, RHI::RHIShaderStage stage, RHI::RHIShaderBytecode& out) -> bool {
        RHI::RHIShaderCompileDesc cd{};
        cd.Source = loaded.Source;
        cd.SourcePath = loaded.VirtualPath;
        cd.IncludeDirs = loaded.IncludeDirs;
        cd.EntryPoint = entry;
        cd.Stage = stage;
        cd.Format = fmt;
        cd.ShaderModel = "6_0";
        cd.HLSLVersion = "2021";
        const auto res = compiler.Compile(cd);
        out = res.Bytecode;
        return res.Success && out.IsValid();
    };
    const bool shadersOk =
        compileEntry("VSMain", RHI::RHIShaderStage::Vertex, m_VertexShader) &&
        compileEntry("PSMain", RHI::RHIShaderStage::Fragment, m_FragmentShader);
    if (didInitCompiler) compiler.Shutdown();
    if (!shadersOk) {
        Shutdown();
        return false;
    }

    {
        nri::RootConstantDesc rc{};
        rc.registerIndex = 0u;
        rc.size = sizeof(FoliageImpostorPushConstants);
        rc.shaderStages = nri::StageBits::GRAPHICS_SHADERS;

        nri::DescriptorRangeDesc s1Ranges[5]{};
        s1Ranges[0] = { 0u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER, nri::DescriptorRangeBits::NONE };
        s1Ranges[1] = { 1u, 1u, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        s1Ranges[2] = { 2u, 1u, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        s1Ranges[3] = { 3u, 1u, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        s1Ranges[4] = { 4u, 1u, nri::DescriptorType::SAMPLER, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };

        nri::DescriptorSetDesc setDesc{};
        setDesc.registerSpace = 1u;
        setDesc.ranges = s1Ranges;
        setDesc.rangeNum = 5u;

        nri::PipelineLayoutDesc pl{};
        pl.rootRegisterSpace = 0u;
        pl.rootConstants = &rc;
        pl.rootConstantNum = 1u;
        pl.descriptorSets = &setDesc;
        pl.descriptorSetNum = 1u;
        pl.shaderStages = nri::StageBits::GRAPHICS_SHADERS;
        if (!m_PipelineLayout.Init(pl)) {
            Shutdown();
            return false;
        }
    }

    if (!m_LinearSampler.Init(RHI::RHISamplerDesc::Trilinear(RHI::RHIAddressMode::ClampToEdge))) {
        Shutdown();
        return false;
    }

    for (size_t i = 0u; i < m_Slots.size(); ++i) {
        auto& slot = m_Slots[i];
        RHI::RHIDescriptorPoolDesc poolDesc{};
        poolDesc.MaxDescriptorSets = kImpostorSetBudget;
        poolDesc.MaxTextures = kImpostorSetBudget * 3u;
        poolDesc.MaxStructuredBuffers = kImpostorSetBudget;
        poolDesc.MaxSamplers = kImpostorSetBudget;
        poolDesc.DebugName = "FoliageImpostorPool_" + std::to_string(i);
        if (!slot.DescriptorPool.Init(poolDesc) || !EnsureRingSlotCapacity(slot, kInitialImpostorCapacity)) {
            Shutdown();
            return false;
        }
    }

    m_RingIndex = 0u;
    m_Initialized = true;
    return true;
}

void FoliageImpostorPass::Shutdown() {
    m_Initialized = false;
    m_Pipelines.clear();
    m_UploadScratch.clear();
    for (auto& slot : m_Slots) {
        slot.Sets.clear();
        slot.SetCursor = 0u;
        slot.DescriptorPool.Shutdown();
        slot.InstanceBuffer.Shutdown();
        slot.InstanceCapacity = 0u;
        slot.InstanceWriteOffset = 0u;
    }
    m_LinearSampler.Shutdown();
    m_PipelineLayout.Shutdown();
    m_VertexShader = {};
    m_FragmentShader = {};
    m_Device = nullptr;
}

void FoliageImpostorPass::BeginFrame() {
    if (!m_Initialized) return;
    m_RingIndex = (m_RingIndex + 1u) % static_cast<uint32_t>(m_Slots.size());
    auto& slot = m_Slots[m_RingIndex];
    slot.InstanceWriteOffset = 0u;
    slot.SetCursor = 0u;
}

bool FoliageImpostorPass::HasEligibleImpostors(const RenderWorld& world) const {
    if (!m_Initialized) return false;
    for (const auto& batch : world.InstancedBatches) {
        if (BatchHasValidImpostor(batch)) return true;
    }
    return false;
}

bool FoliageImpostorPass::EnsureRingSlotCapacity(RingSlot& slot, uint32_t requiredInstances) {
    const uint32_t clampedReq = std::clamp(requiredInstances, kInitialImpostorCapacity, kMaxImpostorCapacity);
    if (slot.InstanceBuffer.IsValid() && slot.InstanceCapacity >= clampedReq) {
        return true;
    }
    uint32_t newCap = std::max(kInitialImpostorCapacity, slot.InstanceCapacity * 2u);
    while (newCap < clampedReq) newCap *= 2u;
    newCap = std::min(newCap, kMaxImpostorCapacity);

    slot.InstanceBuffer.Shutdown();
    if (!slot.InstanceBuffer.Init(RHI::RHIBufferDesc::Structured(
            newCap, sizeof(GPUImpostorInstance), false, RHI::RHIMemoryLocation::HostUpload, "FoliageImpostorInsts"))) {
        slot.InstanceCapacity = 0u;
        return false;
    }
    slot.InstanceCapacity = newCap;
    slot.InstanceWriteOffset = 0u;
    return true;
}

nri::DescriptorSet* FoliageImpostorPass::AllocateOrReuseSet(RingSlot& slot) {
    if (slot.SetCursor < slot.Sets.size()) {
        return slot.Sets[slot.SetCursor++];
    }
    if (slot.Sets.size() >= kImpostorSetBudget) {
        return nullptr;
    }
    nri::DescriptorSet* set = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0u);
    if (set) {
        slot.Sets.push_back(set);
        ++slot.SetCursor;
    }
    return set;
}

bool FoliageImpostorPass::DeclareGraphReads(RenderGraph& graph, const char* passName, const RenderWorld& world) {
    if (!m_Initialized || !passName) return true;

    uint32_t maxInstances = 0u;
    for (const auto& batch : world.InstancedBatches) {
        if (!BatchHasValidImpostor(batch)) continue;
        maxInstances += static_cast<uint32_t>(batch.Instances->size());
        nri::Descriptor* albSRV = batch.ImpostorAlbedoTexture->GetSRV();
        nri::Descriptor* nrmSRV = batch.ImpostorNormalTexture->GetSRV();
        nri::Descriptor* depSRV = batch.ImpostorDepthTexture->GetSRV();
        if ((albSRV && !graph.DeclareRead(passName, albSRV)) ||
            (nrmSRV && !graph.DeclareRead(passName, nrmSRV)) ||
            (depSRV && !graph.DeclareRead(passName, depSRV))) {
            return false;
        }
    }
    if (maxInstances == 0u) return true;

    auto& slot = m_Slots[m_RingIndex];
    if (!EnsureRingSlotCapacity(slot, maxInstances)) {
        return false;
    }
    return graph.DeclareBuffer(passName, slot.InstanceBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
}

nri::Pipeline* FoliageImpostorPass::GetOrCreatePipeline(std::span<const nri::Format> colorFormats,
                                                        nri::Format depthFormat,
                                                        uint8_t sampleCount,
                                                        bool reversedZ) {
    const uint64_t key = MakePipelineKey(colorFormats, depthFormat, sampleCount, reversedZ);
    if (auto it = m_Pipelines.find(key); it != m_Pipelines.end()) {
        return it->second;
    }

    RHI::RHIGraphicsPipelineDesc pd{};
    pd.Layout = &m_PipelineLayout;
    pd.Shaders = { m_VertexShader, m_FragmentShader };
    pd.Rasterizer.CullMode = nri::CullMode::NONE;
    pd.DepthStencil.DepthTestEnable = (depthFormat != nri::Format::UNKNOWN);
    pd.DepthStencil.DepthWriteEnable = (depthFormat != nri::Format::UNKNOWN);
    pd.DepthStencil.DepthCompareOp = reversedZ ? nri::CompareOp::GREATER_EQUAL : nri::CompareOp::LESS_EQUAL;
    pd.DepthStencil.DepthStencilFormat = depthFormat;
    pd.SampleCount = std::max<uint8_t>(1u, sampleCount);
    pd.ColorAttachments.resize(colorFormats.size());
    pd.ColorAttachmentFormats.assign(colorFormats.begin(), colorFormats.end());

    nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(pd);
    if (pso) {
        m_Pipelines.emplace(key, pso);
    }
    return pso;
}

bool FoliageImpostorPass::RenderImpostors(RHI::RHICommandBuffer& cmd,
                                          const RenderWorld& world,
                                          const PerspectiveCamera& camera,
                                          std::span<const nri::Format> colorAttachmentFormats,
                                          nri::Format depthFormat,
                                          uint8_t sampleCount,
                                          bool reversedZ,
                                          uint32_t& outDrawCalls,
                                          uint32_t& outInstanceCount,
                                          const glm::mat4* viewProjOverride,
                                          const glm::vec3* camPosOverride) {
    if (!m_Initialized || !cmd.IsRecording() || colorAttachmentFormats.empty()) {
        return false;
    }

    nri::Pipeline* pso = GetOrCreatePipeline(colorAttachmentFormats, depthFormat, sampleCount, reversedZ);
    if (!pso) {
        return false;
    }

    auto& slot = m_Slots[m_RingIndex];
    const glm::vec3 camPos = camPosOverride ? *camPosOverride : camera.GetPosition();
    const glm::mat4 viewProj = viewProjOverride ? *viewProjOverride : camera.GetViewProjectionMatrixZO();

    const RenderDirectionalLight dirLight = world.DirectionalLight.value_or(RenderDirectionalLight{});
    const glm::vec3 sunDir = (glm::length(dirLight.Direction) > 1e-4f)
        ? glm::normalize(dirLight.Direction)
        : glm::vec3(0.0f, 1.0f, 0.0f);

    bool pipelineBound = false;

    for (const auto& batch : world.InstancedBatches) {
        if (!BatchHasValidImpostor(batch)) continue;

        const float impStartDist = (batch.LODCount >= 2u)
            ? batch.LODDistances[std::min<uint32_t>(batch.LODCount - 1u, 3u)]
            : 0.0f;
        const float cullDist = std::max(impStartDist + 1.0f, batch.CullDistance);
        const float halfDither = std::max(0.5f, batch.DitherTransitionWidth * 0.5f);

        m_UploadScratch.clear();
        const auto& instances = *batch.Instances;
        for (size_t i = 0u; i < instances.size(); ++i) {
            if (!IsInstanceBitVisible(batch, i)) continue;
            const auto& pod = instances[i];
            if ((pod.DensityAndMaskFlags & 1u) == 0u) continue;

            const glm::vec3 pos(pod.TransformRow0[3], pod.TransformRow1[3], pod.TransformRow2[3]);
            const float dist = glm::length(pos - camPos);
            if (dist >= cullDist) continue;
            if (impStartDist > 0.0f && dist < (impStartDist - halfDither)) continue;

            const float sx = glm::length(glm::vec3(pod.TransformRow0[0], pod.TransformRow1[0], pod.TransformRow2[0]));
            const float sy = glm::length(glm::vec3(pod.TransformRow0[1], pod.TransformRow1[1], pod.TransformRow2[1]));
            const float sz = glm::length(glm::vec3(pod.TransformRow0[2], pod.TransformRow1[2], pod.TransformRow2[2]));
            const float scale = std::max({ sx, sy, sz, 0.05f });

            float fade = 1.0f;
            if (impStartDist > 0.0f && dist < (impStartDist + halfDither)) {
                fade = std::clamp((dist - (impStartDist - halfDither)) / (2.0f * halfDither), 0.0f, 1.0f);
            }

            GPUImpostorInstance gpu{};
            gpu.WorldPos = pos;
            gpu.Scale = scale;
            gpu.GroundTintRGBA8 = pod.GroundColorTintRGBA8;
            gpu.PerInstanceRandom = ComputeSeedRandom01(pod.Seed);
            gpu.ImpostorFade = fade;
            gpu.Flags = pod.DensityAndMaskFlags;
            m_UploadScratch.push_back(gpu);
        }

        if (m_UploadScratch.empty()) continue;

        const uint32_t batchCount = static_cast<uint32_t>(m_UploadScratch.size());
        if (slot.InstanceWriteOffset + batchCount > slot.InstanceCapacity) {
            break;
        }
        if (!slot.InstanceBuffer.UpdateData(
                m_UploadScratch.data(),
                static_cast<uint64_t>(batchCount) * sizeof(GPUImpostorInstance),
                static_cast<uint64_t>(slot.InstanceWriteOffset) * sizeof(GPUImpostorInstance))) {
            return false;
        }

        nri::DescriptorSet* set = AllocateOrReuseSet(slot);
        if (!set) break;

        if (!slot.DescriptorPool.UpdateStructuredBuffer(set, 0u, 0u, slot.InstanceBuffer.GetSRV()) ||
            !slot.DescriptorPool.UpdateTexture(set, 1u, 0u, batch.ImpostorAlbedoTexture->GetSRV()) ||
            !slot.DescriptorPool.UpdateTexture(set, 2u, 0u, batch.ImpostorNormalTexture->GetSRV()) ||
            !slot.DescriptorPool.UpdateTexture(set, 3u, 0u, batch.ImpostorDepthTexture->GetSRV()) ||
            !slot.DescriptorPool.UpdateSampler(set, 4u, 0u, m_LinearSampler.GetNative())) {
            return false;
        }

        if (!pipelineBound) {
            cmd.SetDescriptorPool(slot.DescriptorPool.GetNative());
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
            cmd.SetPipeline(pso);
            pipelineBound = true;
        }

        const glm::vec3 ext = 0.5f * glm::max(batch.BoundsMax - batch.BoundsMin, glm::vec3(1.0f));
        const float billboardRadius = std::clamp(glm::length(ext), 1.5f, 12.0f);
        const uint32_t grid = 8u;
        const uint32_t packed = (slot.InstanceWriteOffset << 8u) | (grid & 0xFFu);

        FoliageImpostorPushConstants push{};
        push.ViewProj = viewProj;
        push.CameraPosAndPacked = glm::vec4(camPos, PackUintAsFloatBits(packed));
        push.SunDirAndIntensity = glm::vec4(sunDir, dirLight.Intensity);
        push.SunColorAndAmbient = glm::vec4(dirLight.Color, dirLight.AmbientIntensity);
        push.FadeAndParams = glm::vec4(batch.ScaleToZeroStart, cullDist, batch.DitherTransitionWidth, billboardRadius);

        cmd.SetDescriptorSet(nri::BindPoint::GRAPHICS, 0u, set);
        cmd.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::GRAPHICS);
        cmd.Draw(6u, batchCount, 0u, 0u);

        slot.InstanceWriteOffset += batchCount;
        outDrawCalls += 1u;
        outInstanceCount += batchCount;
    }

    return true;
}

} // namespace Kite
