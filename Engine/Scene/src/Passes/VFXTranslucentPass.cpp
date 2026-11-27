#include "VFXTranslucentPass.hpp"
#include "EnvironmentCoordinator.hpp"
#include "ForwardOpaquePass.hpp"
#include "NativeVFXShaderSource.hpp"
#include "SceneFrameState.hpp"
#include <Axle/FileSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/MaterialTextureCache.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/VFXRenderPlanner.hpp>
#include <Axle/ViewContext.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <algorithm>
#include <array>
#include <cstring>

namespace Axle::Passes {
    using namespace Axle::RHI;

    namespace {
        uint32_t NextPow2(uint32_t v, uint32_t minCap) {
            uint32_t cap = std::max(minCap, 1u);
            while (cap < v && cap < (1u << 28)) {
                cap *= 2u;
            }
            return std::max(cap, v);
        }

        uint32_t PackRenderFlags(const RenderVFXEmitterBatch& batch,
                                 nri::Descriptor* texSRV,
                                 nri::Descriptor* normSRV,
                                 bool softEnabled) {
            uint32_t flags = 0u;
            if (texSRV && batch.UseTexture) flags |= VFXDrawFlag_HasTexture;
            if (batch.SubFrameBlending) flags |= VFXDrawFlag_SubFrameBlending;
            if (normSRV && batch.UseNormalMap) flags |= VFXDrawFlag_HasNormalMap;
            if (batch.LightingEnabled) flags |= VFXDrawFlag_LightingEnabled;
            if (batch.NearFadeEnabled) flags |= VFXDrawFlag_NearFadeEnabled;
            if (batch.FarFadeEnabled) flags |= VFXDrawFlag_FarFadeEnabled;
            if (softEnabled && batch.SoftnessDistance > 0.0f) flags |= VFXDrawFlag_SoftParticles;
            flags |= (static_cast<uint32_t>(batch.ShadingModel) & 3u) << 7u;
            flags |= (static_cast<uint32_t>(batch.BlendMode) & 7u) << 9u;
            return flags;
        }
    } // namespace

    bool VFXTranslucentPass::Init(RHIDevice& device) {
        Shutdown();
        m_Device = &device;

        if (!CompileShaders(device) || !CreatePipelineLayout() || !CreateSharedResources(device)) {
            Shutdown();
            return false;
        }

        // Pre-create common pipelines across all 5 blend modes + reactive
        for (uint8_t bm = 0; bm <= static_cast<uint8_t>(VFXBlendMode::PremultipliedAlpha); ++bm) {
            const auto mode = static_cast<VFXBlendMode>(bm);
            if (!GetOrCreatePipeline(mode, nri::Format::RGBA8_UNORM, nri::Format::D32_SFLOAT, 1, false) ||
                !GetOrCreatePipeline(mode, nri::Format::RGBA16_SFLOAT, nri::Format::D32_SFLOAT, 1, false)) {
                Shutdown();
                return false;
            }
        }
        if (!GetOrCreatePipeline(VFXBlendMode::AlphaBlend, nri::Format::R8_UNORM, nri::Format::D32_SFLOAT, 1, true)) {
            Shutdown();
            return false;
        }

        m_Initialized = true;
        return true;
    }

    void VFXTranslucentPass::Shutdown() {
        m_PreTransparentStage.ClearFrameInputs();
        m_PostTransparentStage.ClearFrameInputs();
        m_PreparedDraws.clear();
        m_Slots.clear();
        m_DisabledProbeCBV.Shutdown();
        m_DisabledDDGICBV.Shutdown();
        m_DisabledFogCBV.Shutdown();
        m_DummyCustomDataBuffer.Shutdown();
        m_DummyRibbonBuffer.Shutdown();
        m_QuadIndexBuffer.Shutdown();
        m_PipelineLayout.Shutdown();
        m_VertexShader = {};
        m_PixelShader = {};
        m_ReactivePixelShader = {};
        m_ReflectionAudit = {};
        m_ActiveSlot = 0;
        m_PreparedThisView = false;
        m_Device = nullptr;
        m_Initialized = false;
    }

    bool VFXTranslucentPass::CompileShaders(RHIDevice& device) {
        auto& compiler = RHIShaderCompiler::Get();
        if (!compiler.IsInitialized() && !compiler.Init()) {
            return false;
        }

        std::string source;
        std::filesystem::path sourcePath = "shaders/VFXParticleUber.hlsl";
        if (FileSystem::Exists(sourcePath)) {
            source = FileSystem::ReadTextFile(sourcePath);
        }
        if (source.empty()) {
            sourcePath = FindSceneShaderPath("VFXParticleUber.hlsl");
            if (!sourcePath.empty() && FileSystem::Exists(sourcePath)) {
                source = FileSystem::ReadTextFile(sourcePath);
            }
        }
        if (source.empty() || source.find("g_VFXParticles") == std::string::npos) {
            source = kNativeVFXShaderSource;
            sourcePath.clear();
        }

        if (!CompileSceneShaderEntry(device, source, sourcePath, "VSMain", RHIShaderStage::Vertex,
                                     m_VertexShader, "VFXTranslucentPass VS") ||
            !CompileSceneShaderEntry(device, source, sourcePath, "PSMain", RHIShaderStage::Fragment,
                                     m_PixelShader, "VFXTranslucentPass PS") ||
            !CompileSceneShaderEntry(device, source, sourcePath, "PSReactive", RHIShaderStage::Fragment,
                                     m_ReactivePixelShader, "VFXTranslucentPass PSReactive")) {
            return false;
        }

        // Reflect & audit space7 contract and root signature DWORD budget (<= 64 DWORDs, 0 push constants)
        RHIShaderReflection vsRefl;
        RHIShaderReflection psRefl;
        if (device.GetBackend() == RHIType::Vulkan) {
            RHIShaderCompileDesc reflDesc;
            reflDesc.Source = source;
            reflDesc.SourcePath = sourcePath.string();
            reflDesc.HLSLVersion = "2021";
            reflDesc.ShaderModel = "6_0";
            reflDesc.Format = RHIShaderFormat::DXIL;
            reflDesc.EntryPoint = "VSMain";
            reflDesc.Stage = RHIShaderStage::Vertex;
            vsRefl = compiler.ReflectFromSource(reflDesc);
            reflDesc.EntryPoint = "PSMain";
            reflDesc.Stage = RHIShaderStage::Fragment;
            psRefl = compiler.ReflectFromSource(reflDesc);
        } else {
            vsRefl = compiler.Reflect(m_VertexShader);
            psRefl = compiler.Reflect(m_PixelShader);
        }
        m_ReflectionAudit = {};
        m_ReflectionAudit.RootConstantCount = 0;
        m_ReflectionAudit.RootDescriptorCount = 6; // b0, b1, b2, b6, b7, b8
        m_ReflectionAudit.DescriptorSetCount = 4;  // space1, space2, space5, space7
        m_ReflectionAudit.TotalRootSignatureDwords =
            m_ReflectionAudit.RootConstantCount +
            m_ReflectionAudit.RootDescriptorCount * 2u +
            m_ReflectionAudit.DescriptorSetCount * 1u;

        auto inspectBindings = [&](const RHIShaderReflection& refl) {
            for (const auto& res : refl.Resources) {
                if (res.Space == 7u && res.Type == RHIResourceType::StructuredBuffer) {
                    if (res.BindPoint == 0u) m_ReflectionAudit.HasSpace7Particles = true;
                    else if (res.BindPoint == 1u) m_ReflectionAudit.HasSpace7DrawIndices = true;
                    else if (res.BindPoint == 2u) m_ReflectionAudit.HasSpace7RibbonNodes = true;
                    else if (res.BindPoint == 3u) m_ReflectionAudit.HasSpace7EmitterHeaders = true;
                }
            }
        };
        inspectBindings(vsRefl);
        inspectBindings(psRefl);

        m_ReflectionAudit.Valid =
            m_ReflectionAudit.TotalRootSignatureDwords <= 64u &&
            m_ReflectionAudit.HasSpace7Particles &&
            m_ReflectionAudit.HasSpace7DrawIndices &&
            m_ReflectionAudit.HasSpace7EmitterHeaders;
        if (!m_ReflectionAudit.Valid) {
            m_ReflectionAudit.Error = "VFXTranslucentPass: space7 reflection or root signature audit failed";
            AXLE_CORE_ERROR("{0}", m_ReflectionAudit.Error);
            return false;
        }
        return true;
    }

    bool VFXTranslucentPass::CreatePipelineLayout() {
        // Zero Push Constants (0/128B Vulkan limit).
        // 6 Root CBVs on space0 -> 12 DWORDs
        nri::RootDescriptorDesc rootDescs[6]{};
        rootDescs[0] = {0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::ALL};             // b0: VFXDrawConstants
        rootDescs[1] = {1u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::ALL};             // b1: SceneConstants
        rootDescs[2] = {2u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER}; // b2: MultiLightBuffer
        rootDescs[3] = {6u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER}; // b6: ReflectionProbeBuffer
        rootDescs[4] = {7u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER}; // b7: VolumetricFogConstants
        rootDescs[5] = {8u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::FRAGMENT_SHADER}; // b8: DDGIConstants

        nri::RootSamplerDesc rootSamplers[2]{};
        rootSamplers[0].registerIndex = 0u;
        rootSamplers[0].desc = RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge).ToNRIDesc();
        rootSamplers[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        rootSamplers[1].registerIndex = 1u;
        rootSamplers[1].desc = RHISamplerDesc::Bilinear(RHIAddressMode::Repeat).ToNRIDesc();
        rootSamplers[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;

        // Set 0 -> space1 (Particle textures t0..t1)
        nri::DescriptorRangeDesc space1Range{};
        space1Range.baseRegisterIndex = 0u;
        space1Range.descriptorNum = 2u;
        space1Range.descriptorType = nri::DescriptorType::TEXTURE;
        space1Range.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        space1Range.flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        // Set 1 -> space2 (IBL t0..t2 + OpaqueSceneColor/Depth t5..t6)
        nri::DescriptorRangeDesc space2Ranges[2]{};
        space2Ranges[0].baseRegisterIndex = 0u;
        space2Ranges[0].descriptorNum = 3u;
        space2Ranges[0].descriptorType = nri::DescriptorType::TEXTURE;
        space2Ranges[0].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        space2Ranges[0].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;
        space2Ranges[1].baseRegisterIndex = 5u;
        space2Ranges[1].descriptorNum = 2u;
        space2Ranges[1].descriptorType = nri::DescriptorType::TEXTURE;
        space2Ranges[1].shaderStages = nri::StageBits::FRAGMENT_SHADER;
        space2Ranges[1].flags = nri::DescriptorRangeBits::PARTIALLY_BOUND;

        // Set 2 -> space5 (FroxelFog t0..t1)
        nri::DescriptorRangeDesc space5Range{};
        space5Range.baseRegisterIndex = 0u;
        space5Range.descriptorNum = 2u;
        space5Range.descriptorType = nri::DescriptorType::TEXTURE;
        space5Range.shaderStages = nri::StageBits::FRAGMENT_SHADER;
        space5Range.flags = nri::DescriptorRangeBits::NONE;

        // Set 3 -> space7 (Vertex-pulling buffers t0..t4)
        nri::DescriptorRangeDesc space7Range{};
        space7Range.baseRegisterIndex = 0u;
        space7Range.descriptorNum = 5u;
        space7Range.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        space7Range.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        space7Range.flags = nri::DescriptorRangeBits::NONE;

        nri::DescriptorSetDesc sets[4]{};
        sets[0] = {1u, &space1Range, 1u};
        sets[1] = {2u, space2Ranges, 2u};
        sets[2] = {5u, &space5Range, 1u};
        sets[3] = {7u, &space7Range, 1u};

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0u;
        layoutDesc.rootConstants = nullptr;
        layoutDesc.rootConstantNum = 0u;
        layoutDesc.rootDescriptors = rootDescs;
        layoutDesc.rootDescriptorNum = 6u;
        layoutDesc.rootSamplers = rootSamplers;
        layoutDesc.rootSamplerNum = 2u;
        layoutDesc.descriptorSets = sets;
        layoutDesc.descriptorSetNum = 4u;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        return m_PipelineLayout.Init(layoutDesc);
    }

    bool VFXTranslucentPass::CreateSharedResources(RHIDevice& device) {
        const std::array<uint16_t, 6> quadIndices = {0u, 1u, 2u, 2u, 3u, 0u};
        if (!m_QuadIndexBuffer.Init(RHIBufferDesc::Index(
                sizeof(quadIndices), RHIMemoryLocation::HostUpload, "VFX_QuadIndexBuffer"), quadIndices.data())) {
            return false;
        }
        const VFXRibbonNode dummyRibbon{};
        if (!m_DummyRibbonBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(VFXRibbonNode), false, RHIMemoryLocation::HostUpload, "VFX_DummyRibbon"), &dummyRibbon)) {
            return false;
        }
        const glm::vec4 dummyCustom{0.0f};
        if (!m_DummyCustomDataBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(glm::vec4), false, RHIMemoryLocation::HostUpload, "VFX_DummyCustomData"), &dummyCustom)) {
            return false;
        }
        const RHIVolumetricFogConstants disabledFog{};
        if (!m_DisabledFogCBV.Init(RHIBufferDesc::Constant(
                sizeof(disabledFog), RHIMemoryLocation::HostUpload, "VFX_DisabledFogCBV"), &disabledFog)) {
            return false;
        }
        const RHIDDGIConstants disabledDDGI{};
        if (!m_DisabledDDGICBV.Init(RHIBufferDesc::Constant(
                sizeof(disabledDDGI), RHIMemoryLocation::HostUpload, "VFX_DisabledDDGICBV"), &disabledDDGI)) {
            return false;
        }
        const RHIReflectionProbeBufferData disabledProbes{};
        if (!m_DisabledProbeCBV.Init(RHIBufferDesc::Constant(
                sizeof(disabledProbes), RHIMemoryLocation::HostUpload, "VFX_DisabledProbeCBV"), &disabledProbes)) {
            return false;
        }

        m_Slots.resize(4);
        for (size_t i = 0; i < m_Slots.size(); ++i) {
            if (!InitSlot(i)) {
                return false;
            }
        }
        (void)device;
        return true;
    }

    bool VFXTranslucentPass::InitSlot(size_t idx) {
        auto& slot = m_Slots[idx];
        const std::string suffix = "Slot" + std::to_string(idx);

        slot.ParticleCapacity = 256u;
        slot.IndexCapacity = 256u;
        slot.HeaderCapacity = 32u;
        slot.DrawSliceCapacity = 32u;

        if (!slot.ParticlesBuffer.Init(RHIBufferDesc::Structured(
                slot.ParticleCapacity, sizeof(VFXRenderParticle), false,
                RHIMemoryLocation::HostUpload, "VFX_Particles_" + suffix)) ||
            !slot.IndicesBuffer.Init(RHIBufferDesc::Structured(
                slot.IndexCapacity, sizeof(uint32_t), false,
                RHIMemoryLocation::HostUpload, "VFX_DrawIndices_" + suffix)) ||
            !slot.HeadersBuffer.Init(RHIBufferDesc::Structured(
                slot.HeaderCapacity, sizeof(VFXEmitterHeader), false,
                RHIMemoryLocation::HostUpload, "VFX_Headers_" + suffix)) ||
            !slot.DrawCBVBuffer.Init(RHIBufferDesc::DynamicConstantPool(
                slot.DrawSliceCapacity, sizeof(VFXDrawConstants),
                RHIMemoryLocation::HostUpload, "VFX_DrawCBV_" + suffix))) {
            return false;
        }

        RHIDescriptorPoolDesc poolDesc = RHIDescriptorPoolDesc::Tier2Bindless(1024u, 256u);
        poolDesc.MaxStructuredBuffers = 128u;
        poolDesc.MaxSamplers = 0u;
        poolDesc.DebugName = "VFXDescriptorPool_" + suffix;
        if (!slot.DescriptorPool.Init(poolDesc)) {
            return false;
        }

        slot.Space2Set = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 1u);
        slot.Space5Set = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 2u);
        slot.Space7Set = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 3u);
        if (!slot.Space2Set || !slot.Space5Set || !slot.Space7Set) {
            return false;
        }
        return RefreshSpace7Set(slot);
    }

    bool VFXTranslucentPass::RefreshSpace7Set(FrameSlot& slot) {
        if (!slot.Space7Set ||
            !slot.ParticlesBuffer.IsValid() || !slot.IndicesBuffer.IsValid() ||
            !slot.HeadersBuffer.IsValid() ||
            !m_DummyRibbonBuffer.IsValid() || !m_DummyCustomDataBuffer.IsValid()) {
            return false;
        }
        return slot.DescriptorPool.UpdateBufferRange(slot.Space7Set, 0u, 0u, {
            slot.ParticlesBuffer.GetSRV(),
            slot.IndicesBuffer.GetSRV(),
            m_DummyRibbonBuffer.GetSRV(),
            slot.HeadersBuffer.GetSRV(),
            m_DummyCustomDataBuffer.GetSRV()
        });
    }

    bool VFXTranslucentPass::IsSlotBusy(RHIDevice& device, const FrameSlot& slot) const {
        if (!slot.DescriptorPool.IsValid()) return true;
        if (slot.LastUsedToken && !device.IsCompleted(slot.LastUsedToken)) return true;
        return slot.DescriptorPool.IsInUse() ||
               device.GetResources().IsInUse(slot.ParticlesBuffer.AcquireLease()) ||
               device.GetResources().IsInUse(slot.IndicesBuffer.AcquireLease()) ||
               device.GetResources().IsInUse(slot.HeadersBuffer.AcquireLease()) ||
               device.GetResources().IsInUse(slot.DrawCBVBuffer.AcquireLease());
    }

    bool VFXTranslucentPass::BeginFrame() {
        m_PreparedThisView = false;
        m_PreparedDraws.clear();
        m_LastDrawCallCount = 0;
        m_LastRenderedParticleCount = 0;
        if (!m_Initialized || !m_Device || m_Slots.empty()) return false;

        m_Device->PollCompletedSubmissions();
        for (size_t offset = 0; offset < m_Slots.size(); ++offset) {
            const size_t idx = (m_ActiveSlot + offset) % m_Slots.size();
            if (!IsSlotBusy(*m_Device, m_Slots[idx])) {
                m_ActiveSlot = idx;
                return true;
            }
        }

        // Grow slot ring cleanly if more overlapping views are active
        if (m_Slots.size() < 8u) {
            const size_t newIdx = m_Slots.size();
            m_Slots.emplace_back();
            if (!InitSlot(newIdx)) {
                m_Slots.pop_back();
                return false;
            }
            m_ActiveSlot = newIdx;
            return true;
        }

        const size_t fallbackIdx = (m_ActiveSlot + 1u) % m_Slots.size();
        if (m_Slots[fallbackIdx].LastUsedToken) {
            m_Device->WaitForCompletion(m_Slots[fallbackIdx].LastUsedToken);
        }
        m_ActiveSlot = fallbackIdx;
        return !IsSlotBusy(*m_Device, m_Slots[m_ActiveSlot]);
    }

    void VFXTranslucentPass::StampCompletion(RHICompletionToken token) {
        m_PreparedThisView = false;
        m_PreparedDraws.clear();
        if (!m_Initialized || !token || m_ActiveSlot >= m_Slots.size()) return;
        auto& slot = m_Slots[m_ActiveSlot];
        if (slot.NeedsCompletionStamp) {
            slot.LastUsedToken = token;
            slot.NeedsCompletionStamp = false;
        }
        m_ActiveSlot = (m_ActiveSlot + 1u) % m_Slots.size();
    }

    bool VFXTranslucentPass::EnsureSlotParticleCapacity(FrameSlot& slot, uint32_t requiredCount, bool& outAllocFailed) {
        outAllocFailed = false;
        if (requiredCount <= slot.ParticleCapacity && slot.ParticlesBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(requiredCount, 256u);
        RHIBuffer replacement;
        if (!replacement.Init(RHIBufferDesc::Structured(
                newCap, sizeof(VFXRenderParticle), false,
                RHIMemoryLocation::HostUpload,
                "VFX_Particles_Slot" + std::to_string(m_ActiveSlot)))) {
            outAllocFailed = true;
            return false;
        }
        slot.ParticlesBuffer = std::move(replacement);
        slot.ParticleCapacity = newCap;
        return RefreshSpace7Set(slot);
    }

    bool VFXTranslucentPass::EnsureSlotIndexCapacity(FrameSlot& slot, uint32_t requiredCount) {
        if (requiredCount <= slot.IndexCapacity && slot.IndicesBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(requiredCount, 256u);
        RHIBuffer replacement;
        if (!replacement.Init(RHIBufferDesc::Structured(
                newCap, sizeof(uint32_t), false,
                RHIMemoryLocation::HostUpload,
                "VFX_DrawIndices_Slot" + std::to_string(m_ActiveSlot)))) {
            return false;
        }
        slot.IndicesBuffer = std::move(replacement);
        slot.IndexCapacity = newCap;
        return RefreshSpace7Set(slot);
    }

    bool VFXTranslucentPass::EnsureSlotHeaderCapacity(FrameSlot& slot, uint32_t requiredCount) {
        if (requiredCount <= slot.HeaderCapacity && slot.HeadersBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(requiredCount, 32u);
        RHIBuffer replacement;
        if (!replacement.Init(RHIBufferDesc::Structured(
                newCap, sizeof(VFXEmitterHeader), false,
                RHIMemoryLocation::HostUpload,
                "VFX_Headers_Slot" + std::to_string(m_ActiveSlot)))) {
            return false;
        }
        slot.HeadersBuffer = std::move(replacement);
        slot.HeaderCapacity = newCap;
        return RefreshSpace7Set(slot);
    }

    bool VFXTranslucentPass::EnsureSlotDrawCBCapacity(FrameSlot& slot, uint32_t requiredSlices) {
        if (requiredSlices <= slot.DrawSliceCapacity && slot.DrawCBVBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(requiredSlices, 32u);
        RHIBuffer replacement;
        if (!replacement.Init(RHIBufferDesc::DynamicConstantPool(
                newCap, sizeof(VFXDrawConstants),
                RHIMemoryLocation::HostUpload,
                "VFX_DrawCBV_Slot" + std::to_string(m_ActiveSlot)))) {
            return false;
        }
        slot.DrawCBVBuffer = std::move(replacement);
        slot.DrawSliceCapacity = newCap;
        return true;
    }

    nri::Pipeline* VFXTranslucentPass::GetOrCreatePipeline(VFXBlendMode blendMode,
                                                             nri::Format colorFormat,
                                                             nri::Format depthFormat,
                                                             uint8_t sampleCount,
                                                             bool reactivePass) {
        if (!m_PipelineLayout.IsValid() || !m_VertexShader.IsValid() ||
            !(reactivePass ? m_ReactivePixelShader.IsValid() : m_PixelShader.IsValid())) {
            return nullptr;
        }

        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &m_PipelineLayout;
        gfxDesc.Shaders = {m_VertexShader, reactivePass ? m_ReactivePixelShader : m_PixelShader};

        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gfxDesc.Rasterizer.FrontCounterClockwise = false;

        gfxDesc.DepthStencil.DepthTestEnable = true;
        gfxDesc.DepthStencil.DepthWriteEnable = false;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS_EQUAL;
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;

        RHIBlendAttachmentDesc blendDesc;
        if (reactivePass) {
            blendDesc.BlendEnabled = true;
            blendDesc.SrcColor = nri::BlendFactor::ONE;
            blendDesc.DstColor = nri::BlendFactor::ONE;
            blendDesc.ColorOp = nri::BlendOp::MAX;
            blendDesc.SrcAlpha = nri::BlendFactor::ONE;
            blendDesc.DstAlpha = nri::BlendFactor::ONE;
            blendDesc.AlphaOp = nri::BlendOp::MAX;
        } else {
            switch (blendMode) {
                case VFXBlendMode::Additive:
                    blendDesc = RHIBlendAttachmentDesc::Additive();
                    break;
                case VFXBlendMode::PremultipliedAlpha:
                    blendDesc = RHIBlendAttachmentDesc::PremultipliedAlpha();
                    break;
                case VFXBlendMode::Multiply:
                    blendDesc.BlendEnabled = true;
                    blendDesc.SrcColor = nri::BlendFactor::DST_COLOR;
                    blendDesc.DstColor = nri::BlendFactor::ZERO;
                    blendDesc.ColorOp = nri::BlendOp::ADD;
                    blendDesc.SrcAlpha = nri::BlendFactor::DST_ALPHA;
                    blendDesc.DstAlpha = nri::BlendFactor::ZERO;
                    blendDesc.AlphaOp = nri::BlendOp::ADD;
                    break;
                case VFXBlendMode::Cutout:
                    blendDesc = RHIBlendAttachmentDesc::Opaque();
                    gfxDesc.DepthStencil.DepthWriteEnable = true;
                    break;
                case VFXBlendMode::AlphaBlend:
                default:
                    blendDesc = RHIBlendAttachmentDesc::AlphaBlend();
                    break;
            }
        }

        gfxDesc.ColorAttachments = {blendDesc};
        gfxDesc.ColorAttachmentFormats = {colorFormat};
        gfxDesc.SampleCount = sampleCount;
        // Zero vertex streams: vertex shader pulls all attributes from space7 StructuredBuffers!
        gfxDesc.VertexInput = RHIVertexInputDesc{};
        return RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
    }

    bool VFXTranslucentPass::PrepareViewData(RenderGraph& graph,
                                               SceneFrameState& fs,
                                               const char* targetPassName,
                                               bool preTransparentStage,
                                               bool useSoftDepth,
                                               bool useFog,
                                               RHITexture* softDepthTex,
                                               uint32_t width,
                                               uint32_t height,
                                               ViewContext& viewCtx,
                                               std::string& outError) {
        if (!m_Initialized || !fs.World || !fs.Camera || !fs.ForwardPass || !fs.EnvCoordinator) {
            outError = "VFXTranslucentPass: missing active frame state";
            return false;
        }

        if (!m_PreparedThisView) {
            if (!BeginFrame()) {
                outError = "VFXTranslucentPass: failed to acquire idle frame slot";
                return false;
            }
            m_PreparedThisView = true;
            m_PreparedDraws.clear();
            m_ScratchParticles.clear();
            m_ScratchSortedIndices.clear();
            m_ScratchHeaders.clear();
            m_ScratchDrawCBBytes.clear();
        }

        FrameSlot& activeSlot = m_Slots[m_ActiveSlot];
        const auto& vfx = fs.World->VFX;

        auto whiteTex = RHIMaterial::GetDefaultWhiteTexture();
        auto flatNormal = RHIMaterial::GetDefaultFlatNormalTexture();
        auto blackTex = RHIMaterial::GetDefaultBlackTexture();
        auto defaultIrr = fs.EnvCoordinator->ActiveIrradiance();
        if (!defaultIrr) defaultIrr = RHIMaterial::GetDefaultIrradianceCubemap();
        auto defaultPref = fs.EnvCoordinator->ActivePrefilter();
        if (!defaultPref) defaultPref = RHIMaterial::GetDefaultPrefilterCubemap();
        auto defaultBRDF = fs.EnvCoordinator->ActiveBRDF();
        if (!defaultBRDF) defaultBRDF = RHIMaterial::GetDefaultBRDFLUT();
        auto emptyFog = RHIMaterial::GetDefaultEmptyFroxelVolumeTexture();
        if (!whiteTex || !flatNormal || !blackTex || !defaultIrr || !defaultPref || !defaultBRDF || !emptyFog) {
            outError = "VFXTranslucentPass: default textures unavailable";
            return false;
        }

        nri::Descriptor* softDepthSRV = (useSoftDepth && softDepthTex && softDepthTex->IsValid())
            ? softDepthTex->GetSRV() : whiteTex->GetSRV();
        nri::Descriptor* opaqueColorSRV = blackTex->GetSRV();
        nri::Descriptor* fogIntSRV = (useFog && fs.FroxelIntegratedTex && fs.FroxelIntegratedTex->IsValid())
            ? fs.FroxelIntegratedTex->GetSRV() : emptyFog->GetSRV();
        nri::Descriptor* fogMediaSRV = (useFog && fs.ResolvedFogMediaTex && fs.ResolvedFogMediaTex->IsValid())
            ? fs.ResolvedFogMediaTex->GetSRV() : emptyFog->GetSRV();
        nri::Descriptor* fogCBV = (useFog && fs.TransparentFogCBV)
            ? fs.TransparentFogCBV : m_DisabledFogCBV.GetCBV();

        // Perform full view packing/upload once (the first VFX stage that prepares for this view)
        if (m_PreparedDraws.empty() && !vfx.IsEmpty()) {
            // Check MSAA soft-particle fallback policy
            if (fs.SampleCount > 1 && vfx.AnySoftParticles()) {
                viewCtx.Diagnostics().AddFallback("vfx_soft_particles_disabled_msaa");
            }

            // Order batches in both stages: PreTransparent first, then PostTransparent
            m_ScratchBatchOrder.clear();
            std::vector<uint32_t> preOrder, postOrder;
            VFXRenderPlanner::OrderBatchesForView(vfx, *fs.Camera, true, preOrder);
            VFXRenderPlanner::OrderBatchesForView(vfx, *fs.Camera, false, postOrder);
            m_ScratchBatchOrder.insert(m_ScratchBatchOrder.end(), preOrder.begin(), preOrder.end());
            m_ScratchBatchOrder.insert(m_ScratchBatchOrder.end(), postOrder.begin(), postOrder.end());

            const uint32_t batchCount = static_cast<uint32_t>(m_ScratchBatchOrder.size());
            if (batchCount > 0) {
                uint32_t totalParticlesRequested = 0;
                for (uint32_t idx : m_ScratchBatchOrder) {
                    totalParticlesRequested += vfx.Batches[idx].ParticleCount;
                }

                bool allocFailed = false;
                if (!EnsureSlotParticleCapacity(activeSlot, totalParticlesRequested, allocFailed)) {
                    if (!allocFailed) {
                        outError = "VFXTranslucentPass: particle buffer descriptor refresh failed";
                        return false;
                    }
                    // Allocation failure: preserve existing ParticleCapacity and draw only batches that fit!
                    viewCtx.Diagnostics().AddFallback("vfx_draw_skipped:buffer_growth_allocation_failed");
                }

                const uint32_t maxFitParticles = activeSlot.ParticleCapacity;
                uint32_t particleCursor = 0;
                uint32_t indexCursor = 0;
                uint32_t headerCursor = 0;
                uint32_t drawCursor = 0;

                std::vector<uint32_t> localIndices;
                m_ScratchDrawCBBytes.resize(static_cast<size_t>(batchCount) * sizeof(VFXDrawConstants), 0);

                for (uint32_t bOrderIdx : m_ScratchBatchOrder) {
                    const auto& batch = vfx.Batches[bOrderIdx];
                    if (batch.ParticleCount == 0 || batch.HeaderIndex >= vfx.EmitterHeaders.size()) continue;
                    if (batch.GeometryMode != VFXGeometryMode::Billboard) continue;
                    if (batch.ParticleOffset + batch.ParticleCount > vfx.Particles.size()) continue;

                    if (particleCursor + batch.ParticleCount > maxFitParticles) {
                        viewCtx.Diagnostics().AddFallback("vfx_draw_skipped:buffer_growth_allocation_failed");
                        continue;
                    }

                    const VFXRenderParticle* batchSrcParticles = vfx.Particles.data() + batch.ParticleOffset;
                    const VFXEmitterHeader& batchHdr = vfx.EmitterHeaders[batch.HeaderIndex];
                    VFXRenderPlanner::BuildSortedIndices(
                        batchSrcParticles, batchHdr, batch, *fs.Camera, m_ScratchSortKeys, localIndices);

                    const size_t prevPSize = m_ScratchParticles.size();
                    m_ScratchParticles.resize(prevPSize + batch.ParticleCount);
                    std::memcpy(m_ScratchParticles.data() + prevPSize,
                                batchSrcParticles,
                                static_cast<size_t>(batch.ParticleCount) * sizeof(VFXRenderParticle));

                    const size_t prevISize = m_ScratchSortedIndices.size();
                    m_ScratchSortedIndices.resize(prevISize + localIndices.size());
                    std::memcpy(m_ScratchSortedIndices.data() + prevISize,
                                localIndices.data(),
                                localIndices.size() * sizeof(uint32_t));

                    m_ScratchHeaders.push_back(batchHdr);

                    auto texPtr = (batch.Material.UseTexture && fs.MaterialTextures && !batch.Material.TexturePath.empty())
                        ? fs.MaterialTextures->Get(batch.Material.TexturePath, true) : nullptr;
                    auto normPtr = (batch.Material.UseNormalMap && fs.MaterialTextures && !batch.Material.NormalMapPath.empty())
                        ? fs.MaterialTextures->Get(batch.Material.NormalMapPath, false) : nullptr;
                    nri::Descriptor* texSRV = (texPtr && texPtr->IsValid()) ? texPtr->GetSRV() : nullptr;
                    nri::Descriptor* normSRV = (normPtr && normPtr->IsValid()) ? normPtr->GetSRV() : nullptr;

                    while (activeSlot.Space1Sets.size() <= drawCursor) {
                        nri::DescriptorSet* newSet = activeSlot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0u);
                        if (!newSet) {
                            outError = "VFXTranslucentPass: failed to allocate space1 descriptor set";
                            return false;
                        }
                        activeSlot.Space1Sets.push_back(newSet);
                    }
                    nri::DescriptorSet* matSet = activeSlot.Space1Sets[drawCursor];
                    if (!activeSlot.DescriptorPool.UpdateTextureRange(matSet, 0u, 0u, {
                            texSRV ? texSRV : whiteTex->GetSRV(),
                            normSRV ? normSRV : flatNormal->GetSRV()})) {
                        outError = "VFXTranslucentPass: failed to update space1 descriptor set";
                        return false;
                    }

                    VFXDrawConstants cb{};
                    cb.EmitterHeaderIdx = headerCursor;
                    cb.BaseParticleOffset = particleCursor;
                    cb.BaseIndexOffset = indexCursor;
                    cb.RenderFlags = PackRenderFlags(batch, texSRV, normSRV, useSoftDepth);
                    cb.FrameDeltaSeconds = 1.0f / 60.0f;
                    cb.MaterialTint = batch.Material.BaseColor;
                    cb.MaterialEmission = glm::vec4(batch.Material.EmissiveColor, batch.Material.EmissiveIntensity);
                    cb.UVTransform = glm::vec4(batch.Material.UVScale, batch.Material.UVOffset);
                    cb.MaterialPBR = glm::vec4(
                        batch.Material.Roughness,
                        batch.Material.Metallic,
                        batch.Material.AO,
                        batch.Material.AlphaCutoff);
                    cb.CustomAxisAndSoft = glm::vec4(batch.CustomAxis, batch.SoftnessDistance);
                    cb.CameraNearFarScreen = glm::vec4(
                        fs.Camera->GetNearClip(),
                        fs.Camera->GetFarClip(),
                        1.0f / static_cast<float>(std::max(1u, width)),
                        1.0f / static_cast<float>(std::max(1u, height)));

                    const uint32_t cbOffset = drawCursor * static_cast<uint32_t>(sizeof(VFXDrawConstants));
                    std::memcpy(m_ScratchDrawCBBytes.data() + cbOffset, &cb, sizeof(VFXDrawConstants));

                    VFXPreparedDrawItem item{};
                    item.BatchIndex = bOrderIdx;
                    item.ParticleCount = batch.ParticleCount;
                    item.DrawCBOffsetBytes = cbOffset;
                    item.BlendMode = batch.BlendMode;
                    item.SortLayer = batch.SortLayer;
                    item.PreTransparent = (batch.SortLayer < 0);
                    item.MaterialSet = matSet;
                    item.TextureSRV = texSRV ? texSRV : whiteTex->GetSRV();
                    item.NormalSRV = normSRV ? normSRV : flatNormal->GetSRV();
                    m_PreparedDraws.push_back(item);

                    particleCursor += batch.ParticleCount;
                    indexCursor += static_cast<uint32_t>(localIndices.size());
                    headerCursor += 1u;
                    drawCursor += 1u;
                }

                if (!m_PreparedDraws.empty()) {
                    if (!EnsureSlotIndexCapacity(activeSlot, static_cast<uint32_t>(m_ScratchSortedIndices.size())) ||
                        !EnsureSlotHeaderCapacity(activeSlot, static_cast<uint32_t>(m_ScratchHeaders.size())) ||
                        !EnsureSlotDrawCBCapacity(activeSlot, drawCursor)) {
                        outError = "VFXTranslucentPass: failed to allocate index/header/CBV buffers";
                        return false;
                    }

                    if (!activeSlot.ParticlesBuffer.UpdateData(
                            m_ScratchParticles.data(),
                            m_ScratchParticles.size() * sizeof(VFXRenderParticle)) ||
                        !activeSlot.IndicesBuffer.UpdateData(
                            m_ScratchSortedIndices.data(),
                            m_ScratchSortedIndices.size() * sizeof(uint32_t)) ||
                        !activeSlot.HeadersBuffer.UpdateData(
                            m_ScratchHeaders.data(),
                            m_ScratchHeaders.size() * sizeof(VFXEmitterHeader)) ||
                        !activeSlot.DrawCBVBuffer.UpdateData(
                            m_ScratchDrawCBBytes.data(),
                            static_cast<size_t>(drawCursor) * sizeof(VFXDrawConstants))) {
                        outError = "VFXTranslucentPass: failed to upload GPU particle buffers";
                        return false;
                    }
                }

                // Update space2 and space5 sets for active slot
                if (!activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.Space2Set, 0u, 0u, {
                        defaultIrr->GetSRV(), defaultPref->GetSRV(), defaultBRDF->GetSRV()}) ||
                    !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.Space2Set, 1u, 0u, {
                        opaqueColorSRV, softDepthSRV}) ||
                    !activeSlot.DescriptorPool.UpdateTextureRange(activeSlot.Space5Set, 0u, 0u, {
                        fogIntSRV, fogMediaSRV})) {
                    outError = "VFXTranslucentPass: failed to update scene/fog descriptor sets";
                    return false;
                }
                activeSlot.NeedsCompletionStamp = true;
            }
        }

        // Declare graph dependencies for targetPassName
        bool hasStageDraws = false;
        for (const auto& draw : m_PreparedDraws) {
            if (draw.PreTransparent == preTransparentStage) {
                hasStageDraws = true;
                break;
            }
        }
        if (!hasStageDraws) return true;

        if (!graph.DeclareRead(targetPassName, fs.ForwardPass->GetSceneConstantBuffer().GetCBV()) ||
            !graph.DeclareRead(targetPassName, fs.ForwardPass->GetLightBuffer().GetCBV()) ||
            !graph.DeclareRead(targetPassName, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV()) ||
            !graph.DeclareRead(targetPassName, fogCBV) ||
            !graph.DeclareRead(targetPassName, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV()) ||
            !graph.DeclareRead(targetPassName, activeSlot.DrawCBVBuffer.GetCBV()) ||
            !graph.DeclareBuffer(targetPassName, m_QuadIndexBuffer.AcquireLease(), RHIAccess::IndexBuffer) ||
            !graph.DeclareRead(targetPassName, activeSlot.Space2Set) ||
            !graph.DeclareRead(targetPassName, activeSlot.Space5Set) ||
            !graph.DeclareRead(targetPassName, activeSlot.Space7Set) ||
            !graph.DeclareRead(targetPassName, defaultIrr->GetSRV()) ||
            !graph.DeclareRead(targetPassName, defaultPref->GetSRV()) ||
            !graph.DeclareRead(targetPassName, defaultBRDF->GetSRV()) ||
            !graph.DeclareRead(targetPassName, opaqueColorSRV) ||
            !graph.DeclareRead(targetPassName, softDepthSRV) ||
            !graph.DeclareRead(targetPassName, fogIntSRV) ||
            !graph.DeclareRead(targetPassName, fogMediaSRV) ||
            !graph.DeclareBuffer(targetPassName, activeSlot.ParticlesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(targetPassName, activeSlot.IndicesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(targetPassName, m_DummyRibbonBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(targetPassName, activeSlot.HeadersBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(targetPassName, m_DummyCustomDataBuffer.AcquireLease(), RHIAccess::ShaderResourceRead)) {
            outError = "VFXTranslucentPass: failed to declare RenderGraph reads";
            return false;
        }

        for (const auto& draw : m_PreparedDraws) {
            if (draw.PreTransparent != preTransparentStage) continue;
            if (!graph.DeclareRead(targetPassName, draw.MaterialSet) ||
                !graph.DeclareRead(targetPassName, draw.TextureSRV) ||
                !graph.DeclareRead(targetPassName, draw.NormalSRV)) {
                outError = "VFXTranslucentPass: failed to declare material descriptor reads";
                return false;
            }
        }

        return true;
    }

    bool VFXTranslucentPass::DeclareReactiveReads(RenderGraph& graph,
                                                    const char* passName,
                                                    const SceneFrameState& fs) const {
        if (m_PreparedDraws.empty() || !m_Initialized || !fs.ForwardPass || !fs.EnvCoordinator) return true;
        const auto& activeSlot = m_Slots[m_ActiveSlot];
        if (!activeSlot.Space2Set || !activeSlot.Space5Set || !activeSlot.Space7Set) return true;

        nri::Descriptor* fogCBV = (fs.UseFog && fs.TransparentFogCBV)
            ? fs.TransparentFogCBV : m_DisabledFogCBV.GetCBV();

        if (!graph.DeclareRead(passName, fs.ForwardPass->GetSceneConstantBuffer().GetCBV()) ||
            !graph.DeclareRead(passName, fs.ForwardPass->GetLightBuffer().GetCBV()) ||
            !graph.DeclareRead(passName, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV()) ||
            !graph.DeclareRead(passName, fogCBV) ||
            !graph.DeclareRead(passName, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV()) ||
            !graph.DeclareRead(passName, activeSlot.DrawCBVBuffer.GetCBV()) ||
            !graph.DeclareBuffer(passName, m_QuadIndexBuffer.AcquireLease(), RHIAccess::IndexBuffer) ||
            !graph.DeclareRead(passName, activeSlot.Space2Set) ||
            !graph.DeclareRead(passName, activeSlot.Space5Set) ||
            !graph.DeclareRead(passName, activeSlot.Space7Set) ||
            !graph.DeclareBuffer(passName, activeSlot.ParticlesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.IndicesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, m_DummyRibbonBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, activeSlot.HeadersBuffer.AcquireLease(), RHIAccess::ShaderResourceRead) ||
            !graph.DeclareBuffer(passName, m_DummyCustomDataBuffer.AcquireLease(), RHIAccess::ShaderResourceRead)) {
            return false;
        }
        for (const auto& draw : m_PreparedDraws) {
            if (!graph.DeclareRead(passName, draw.MaterialSet) ||
                !graph.DeclareRead(passName, draw.TextureSRV) ||
                !graph.DeclareRead(passName, draw.NormalSRV)) {
                return false;
            }
        }
        return true;
    }

    bool VFXTranslucentPass::RecordReactiveDraws(RHICommandBuffer& commands,
                                                   PassRecorder& recorder,
                                                   SceneFrameState& fs,
                                                   nri::Format depthFormat,
                                                   uint8_t sampleCount,
                                                   uint32_t& drawCallCount) {
        if (m_PreparedDraws.empty()) return true;
        if (!m_Initialized || !fs.ForwardPass || !fs.EnvCoordinator) return false;
        auto& activeSlot = m_Slots[m_ActiveSlot];

        nri::Pipeline* pipeline = GetOrCreatePipeline(
            VFXBlendMode::AlphaBlend, nri::Format::R8_UNORM, depthFormat, sampleCount, true);
        if (!pipeline) return false;

        commands.SetPipeline(pipeline);
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
        activeSlot.DescriptorPool.Bind(commands.GetNative());

        nri::Descriptor* fogCBV = (fs.UseFog && fs.TransparentFogCBV)
            ? fs.TransparentFogCBV : m_DisabledFogCBV.GetCBV();
        commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
        commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
        commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(4u, fogCBV);
        commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_DisabledDDGICBV.GetCBV());

        if (!recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) ||
            !recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) ||
            !recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS)) {
            return false;
        }
        commands.SetIndexBuffer(m_QuadIndexBuffer, 0u, nri::IndexType::UINT16);

        for (const auto& draw : m_PreparedDraws) {
            if (draw.ParticleCount == 0) continue;
            commands.SetRootDescriptor(0u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) return false;
            commands.DrawIndexed(6u, draw.ParticleCount, 0u, 0, 0u);
            drawCallCount += 1u;
        }
        return commands.IsRecording();
    }

    RenderPassResult VFXTranslucentPass::StagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner || !m_Owner->IsInitialized()) {
            return RenderPassResult::Failed("VFXTranslucent: uninitialized");
        }
        if (!m_Binding.has_value() || !m_Binding->Enabled || !m_Binding->FrameState) {
            return {RenderPassStatus::Disabled, m_PreTransparent ? "VFXTranslucentPre: disabled" : "VFXTranslucent: disabled"};
        }
        if (!context.World || !context.Camera || !context.Settings || !context.View ||
            !context.Graph || !context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("VFXTranslucent: incomplete active frame context");
        }
        return {};
    }

    void VFXTranslucentPass::StagePass::Declare(RenderGraph& graph) {
        if (!m_Binding.has_value() || !m_Binding->Enabled) return;
        const auto& b = *m_Binding;
        using Layout = RHIResourceLayout;
        using Access = RenderGraph::Access;
        using Load = RenderGraph::Load;

        if (b.CopyDepth) {
            graph.AddPass("VFXDepthCopy", {
                {b.SceneDepth, Layout::CopySource},
                {b.SoftDepth, Layout::CopyDest, Access::Write}});
        }

        std::vector<RenderGraph::Use> uses{{b.SceneColor, Layout::ColorAttachment, Access::Write, Load::Load}};
        if (b.SceneDepthDSV) {
            uses.push_back({b.SceneDepth, Layout::DepthStencilWrite, Access::Write, Load::Load});
        }
        if (b.UseSoftDepth) {
            uses.push_back({b.SoftDepth, Layout::ShaderResource});
        }
        if (b.UseFog) {
            uses.push_back({b.FogIntegrated, Layout::ShaderResource});
            uses.push_back({b.FogResolved, Layout::ShaderResource});
        }
        graph.AddPass(GetName(), std::move(uses));
    }

    RenderPassResult VFXTranslucentPass::StagePass::Prepare(const RenderPassContext& context) {
        if (!m_Owner || !m_Binding.has_value() || !m_Binding->Enabled || !m_Binding->FrameState) {
            return RenderPassResult::Failed("VFXTranslucent: missing frame binding");
        }
        m_Recorder.Reset(&context);
        const auto& b = *m_Binding;
        auto& fs = *b.FrameState;

        if (!fs.PrepareSceneQueues(*context.Graph)) {
            return RenderPassResult::Failed(fs.QueuesPrepareError.empty()
                ? "VFXTranslucent: queue preparation failed"
                : fs.QueuesPrepareError);
        }

        std::string prepError;
        if (!m_Owner->PrepareViewData(
                *context.Graph, fs, GetName(), m_PreTransparent,
                b.UseSoftDepth, b.UseFog, b.SoftDepthTexture, b.Width, b.Height,
                *context.View, prepError)) {
            return RenderPassResult::Failed(prepError.empty() ? "VFXTranslucent: prepare failed" : prepError);
        }
        return {};
    }

    RenderPassResult VFXTranslucentPass::StagePass::Record(const RenderPassContext& context) {
        if (!m_Owner || !m_Binding.has_value() || !m_Binding->FrameState || !context.Commands) {
            return RenderPassResult::Failed("VFXTranslucent: missing record inputs");
        }
        m_Recorder.SetContext(&context);
        const auto& b = *m_Binding;
        auto& fs = *b.FrameState;
        auto& commands = *context.Commands;

        if (b.CopyDepth) {
            if (!m_Recorder.BeginPass("VFXDepthCopy") || !b.SoftDepthTexture || !b.SceneDepthTexture) {
                return RenderPassResult::Failed("VFXDepthCopy: recording failed");
            }
            commands.CopyTexture(*b.SoftDepthTexture->GetNative(), nullptr, *b.SceneDepthTexture, nullptr);
        }

        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VFXTranslucent: begin pass failed");
        }

        bool anyForStage = false;
        for (const auto& draw : m_Owner->m_PreparedDraws) {
            if (draw.PreTransparent == m_PreTransparent && draw.ParticleCount > 0) {
                anyForStage = true;
                break;
            }
        }
        if (!anyForStage) {
            return {};
        }

        nri::AttachmentDesc colorAtt{};
        colorAtt.descriptor = b.SceneTargetRTV;
        colorAtt.loadOp = nri::LoadOp::LOAD;
        colorAtt.storeOp = nri::StoreOp::STORE;
        nri::RenderingDesc renderDesc{};
        renderDesc.colors = &colorAtt;
        renderDesc.colorNum = 1;
        nri::AttachmentDesc depthAtt{};
        if (b.SceneDepthDSV) {
            depthAtt.descriptor = b.SceneDepthDSV;
            depthAtt.loadOp = nri::LoadOp::LOAD;
            depthAtt.storeOp = nri::StoreOp::STORE;
            renderDesc.depth = depthAtt;
        }
        m_Recorder.BeginRendering(renderDesc);

        const ViewPixelRect vpRect = b.ViewportPixelRect.IsEmpty()
            ? ViewPixelRect{0u, 0u, b.Width, b.Height}
            : b.ViewportPixelRect;
        commands.SetViewport({
            static_cast<float>(vpRect.X),
            static_cast<float>(vpRect.Y),
            static_cast<float>(vpRect.Width),
            static_cast<float>(vpRect.Height),
            0.0f, 1.0f});
        commands.SetScissor({
            static_cast<int16_t>(vpRect.X),
            static_cast<int16_t>(vpRect.Y),
            static_cast<nri::Dim_t>(vpRect.Width),
            static_cast<nri::Dim_t>(vpRect.Height)});

        auto& activeSlot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        commands.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_Owner->m_PipelineLayout);
        activeSlot.DescriptorPool.Bind(commands.GetNative());

        nri::Descriptor* fogCBV = (b.UseFog && fs.TransparentFogCBV)
            ? fs.TransparentFogCBV : m_Owner->m_DisabledFogCBV.GetCBV();
        commands.SetRootDescriptor(1u, fs.ForwardPass->GetSceneConstantBuffer().GetCBV());
        commands.SetRootDescriptor(2u, fs.ForwardPass->GetLightBuffer().GetCBV());
        commands.SetRootDescriptor(3u, fs.EnvCoordinator->GetReflectionProbeBuffer().GetCBV());
        commands.SetRootDescriptor(4u, fogCBV);
        commands.SetRootDescriptor(5u, fs.ActiveForwardDDGICBV ? fs.ActiveForwardDDGICBV : m_Owner->m_DisabledDDGICBV.GetCBV());

        if (!m_Recorder.BindDescriptor(1u, activeSlot.Space2Set, nri::BindPoint::GRAPHICS) ||
            !m_Recorder.BindDescriptor(2u, activeSlot.Space5Set, nri::BindPoint::GRAPHICS) ||
            !m_Recorder.BindDescriptor(3u, activeSlot.Space7Set, nri::BindPoint::GRAPHICS)) {
            m_Recorder.EndRendering();
            return RenderPassResult::Failed("VFXTranslucent: descriptor binding failed");
        }
        commands.SetIndexBuffer(m_Owner->m_QuadIndexBuffer, 0u, nri::IndexType::UINT16);

        nri::Pipeline* currentPipeline = nullptr;
        for (const auto& draw : m_Owner->m_PreparedDraws) {
            if (draw.PreTransparent != m_PreTransparent || draw.ParticleCount == 0) continue;

            nri::Pipeline* pipeline = m_Owner->GetOrCreatePipeline(
                draw.BlendMode, b.SceneTargetFormat, b.DepthFormat, b.SampleCount, false);
            if (!pipeline) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("VFXTranslucent: pipeline creation failed");
            }
            if (pipeline != currentPipeline) {
                commands.SetPipeline(pipeline);
                currentPipeline = pipeline;
            }
            commands.SetRootDescriptor(0u, activeSlot.DrawCBVBuffer.GetCBV(), draw.DrawCBOffsetBytes);
            if (!m_Recorder.BindDescriptor(0u, draw.MaterialSet, nri::BindPoint::GRAPHICS)) {
                m_Recorder.EndRendering();
                return RenderPassResult::Failed("VFXTranslucent: material descriptor bind failed");
            }
            commands.DrawIndexed(6u, draw.ParticleCount, 0u, 0, 0u);
            m_Owner->m_LastDrawCallCount += 1u;
            m_Owner->m_LastRenderedParticleCount += draw.ParticleCount;
            if (b.DrawCallCount) *b.DrawCallCount += 1u;
        }

        m_Recorder.EndRendering();
        return commands.IsRecording()
            ? RenderPassResult{}
            : RenderPassResult::Failed("VFXTranslucent: command recording error");
    }

    void VFXTranslucentPass::StagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.EndRendering();
        m_Recorder.Reset();
        m_Binding.reset();
    }

} // namespace Axle::Passes
