#include <Kite/RHIPhysicsDebugRenderer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIPipeline.hpp>

#include <iostream>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <limits>
#include <glm/gtc/matrix_transform.hpp>

namespace Kite {

    namespace Internal {
        JoltInitHelper::JoltInitHelper() = default;
    }

    RHIPhysicsDebugRenderer::RHIPhysicsDebugRenderer()
        : Internal::JoltInitHelper()
    {
        m_DepthTestedVertices.reserve(INITIAL_VERTEX_CAPACITY);
    }

    RHIPhysicsDebugRenderer::~RHIPhysicsDebugRenderer() {
        Shutdown();
    }

    bool RHIPhysicsDebugRenderer::Init(RHI::RHIDevice& device) {
        if (m_Initialized) return true;
        m_Device = &device;

        if (!CompileShaders(device)) {
            KITE_CORE_ERROR("RHIPhysicsDebugRenderer: Failed to compile PhysicsWireframe.hlsl");
            return false;
        }

        if (!CreatePipelineLayout(device)) {
            KITE_CORE_ERROR("RHIPhysicsDebugRenderer: Failed to create pipeline layout");
            return false;
        }

        if (!CreateBuffers(device)) {
            KITE_CORE_ERROR("RHIPhysicsDebugRenderer: Failed to allocate GPU line buffers");
            return false;
        }

        // Pre-cache default SDR and HDR line pipelines (with and without depth test)
        m_PipelineSDR_Depth   = GetOrCreatePipeline(nri::Format::RGBA8_UNORM, nri::Format::D32_SFLOAT, 1, true);
        m_PipelineSDR_NoDepth = GetOrCreatePipeline(nri::Format::RGBA8_UNORM, nri::Format::D32_SFLOAT, 1, false);
        m_PipelineHDR_Depth   = GetOrCreatePipeline(nri::Format::RGBA16_SFLOAT, nri::Format::D32_SFLOAT, 1, true);
        m_PipelineHDR_NoDepth = GetOrCreatePipeline(nri::Format::RGBA16_SFLOAT, nri::Format::D32_SFLOAT, 1, false);

        if (!m_PipelineSDR_Depth || !m_PipelineSDR_NoDepth) {
            KITE_CORE_ERROR("RHIPhysicsDebugRenderer: Failed to create default graphics pipelines");
            return false;
        }

        m_Initialized = true;
        KITE_CORE_INFO("RHIPhysicsDebugRenderer: Successfully initialized line wireframe pipeline (Initial: {0}, Max: {1} vertices).",
                       INITIAL_VERTEX_CAPACITY, MAX_VERTICES_PER_BATCH);
        return true;
    }

    void RHIPhysicsDebugRenderer::Shutdown() {
        if (!m_Initialized) return;

        for (auto& slot : m_BufferSlots) {
            slot.VertexBuffer.Shutdown();
            slot.ConstantBuffer.Shutdown();
            slot.LastUsedToken = {};
        }
        m_BufferSlots.clear();
        m_ActiveBufferSlot = 0;
        m_PipelineLayout.Shutdown();

        m_VertexShader = {};
        m_PixelShader = {};

        m_PipelineSDR_Depth = nullptr;
        m_PipelineSDR_NoDepth = nullptr;
        m_PipelineHDR_Depth = nullptr;
        m_PipelineHDR_NoDepth = nullptr;

        m_DepthTestedVertices.clear();
        m_XRayVertices.clear();
        m_PreparedVertexCount = 0;
        m_PreparedDepthTestedVertexCount = 0;
        m_PreparedXRayVertexCount = 0;
        m_Device = nullptr;
        m_Initialized = false;
        m_InBatch = false;
    }

    bool RHIPhysicsDebugRenderer::CompileShaders(RHI::RHIDevice& device) {
        std::filesystem::path shaderPath = "Resources/Shaders/PhysicsWireframe.hlsl";
        if (!std::filesystem::exists(shaderPath)) {
            shaderPath = "Engine/Resources/Shaders/PhysicsWireframe.hlsl";
        }
        if (!std::filesystem::exists(shaderPath)) {
            shaderPath = "../Engine/Resources/Shaders/PhysicsWireframe.hlsl";
        }
        if (!std::filesystem::exists(shaderPath)) {
            shaderPath = "../../Engine/Resources/Shaders/PhysicsWireframe.hlsl";
        }
        if (!std::filesystem::exists(shaderPath)) {
            shaderPath = "../../../../Engine/Resources/Shaders/PhysicsWireframe.hlsl";
        }

        std::string shaderSource;
        if (std::filesystem::exists(shaderPath)) {
            std::ifstream file(shaderPath);
            if (!file.is_open()) return false;
            std::stringstream ss;
            ss << file.rdbuf();
            shaderSource = ss.str();
        } else {
            for (const auto& candidate : {
                     FileSystem::ResolveAssetPath("shaders/PhysicsWireframe.hlsl"),
                     PathFromUtf8("shaders/PhysicsWireframe.hlsl"),
                 }) {
                if (FileSystem::Exists(candidate)) {
                    shaderPath = candidate;
                    shaderSource = FileSystem::ReadTextFile(candidate);
                    break;
                }
            }
        }

        if (shaderSource.empty()) {
            KITE_CORE_ERROR("RHIPhysicsDebugRenderer: Shader not found at '{0}'", PathToUtf8(shaderPath));
            return false;
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();

        // Vertex Shader
        RHI::RHIShaderCompileDesc vsDesc;
        vsDesc.Source = shaderSource;
        vsDesc.SourcePath = shaderPath.string();
        vsDesc.EntryPoint = "VSMain";
        vsDesc.Stage = RHI::RHIShaderStage::Vertex;
        vsDesc.HLSLVersion = "2021";
        vsDesc.ShaderModel = "6_0";
        vsDesc.Format = (device.GetCapabilities().ActiveBackend == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV : RHI::RHIShaderFormat::DXIL;
        vsDesc.Optimization = true;

        auto vsResult = compiler.Compile(vsDesc);
        if (!vsResult.Success) {
            KITE_CORE_ERROR("RHIPhysicsDebugRenderer VS Error: {0}", vsResult.ErrorMessage);
            return false;
        }
        m_VertexShader = vsResult.Bytecode;

        // Pixel Shader
        RHI::RHIShaderCompileDesc psDesc = vsDesc;
        psDesc.EntryPoint = "PSMain";
        psDesc.Stage = RHI::RHIShaderStage::Fragment;

        auto psResult = compiler.Compile(psDesc);
        if (!psResult.Success) {
            KITE_CORE_ERROR("RHIPhysicsDebugRenderer PS Error: {0}", psResult.ErrorMessage);
            return false;
        }
        m_PixelShader = psResult.Bytecode;

        return true;
    }

    bool RHIPhysicsDebugRenderer::CreatePipelineLayout(RHI::RHIDevice& device) {
        (void)device;
        // Root Constant Buffer at b0, space 0
        nri::RootDescriptorDesc rootDesc = {};
        rootDesc.registerIndex = 0;
        rootDesc.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;

        nri::PipelineLayoutDesc layoutDesc = {};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootDescriptors = &rootDesc;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;

        return m_PipelineLayout.Init(layoutDesc);
    }

    bool RHIPhysicsDebugRenderer::EnsureSlotBuffers(size_t slotIndex) {
        if (slotIndex >= m_BufferSlots.size()) {
            m_BufferSlots.resize(slotIndex + 1);
        }
        auto& slot = m_BufferSlots[slotIndex];
        if (!slot.ConstantBuffer.IsValid()) {
            if (!slot.ConstantBuffer.Init(RHI::RHIBufferDesc::Constant(
                    sizeof(RHIPhysicsDebugConstants), RHI::RHIMemoryLocation::HostUpload, "PhysicsDebug_CBV"))) {
                return false;
            }
        }
        if (!slot.VertexBuffer.IsValid()) {
            uint64_t vbSize = sizeof(RHIDebugLineVertex) * INITIAL_VERTEX_CAPACITY;
            if (!slot.VertexBuffer.Init(RHI::RHIBufferDesc::Vertex(
                    vbSize, RHI::RHIMemoryLocation::HostUpload, "PhysicsDebug_LineVB"))) {
                return false;
            }
            slot.VertexCapacity = INITIAL_VERTEX_CAPACITY;
        }
        return true;
    }

    bool RHIPhysicsDebugRenderer::CreateBuffers(RHI::RHIDevice& device) {
        (void)device;
        m_BufferSlots.clear();
        m_ActiveBufferSlot = 0;
        return EnsureSlotBuffers(0);
    }

    bool RHIPhysicsDebugRenderer::PrepareFrameSlot() {
        if (!m_Initialized || !m_Device) return false;
        m_Device->PollCompletedSubmissions();
        const auto& resources = m_Device->GetResources();
        auto isSlotBusy = [&](const FrameBufferSlot& slot) -> bool {
            if (!slot.ConstantBuffer.IsValid() || !slot.VertexBuffer.IsValid()) return true;
            if (slot.LastUsedToken && !m_Device->IsCompleted(slot.LastUsedToken)) return true;
            return resources.IsInUse(slot.ConstantBuffer.AcquireLease()) ||
                   resources.IsInUse(slot.VertexBuffer.AcquireLease());
        };
        for (size_t step = 0; step < m_BufferSlots.size(); ++step) {
            const size_t idx = (m_ActiveBufferSlot + step) % m_BufferSlots.size();
            if (!isSlotBusy(m_BufferSlots[idx])) {
                m_ActiveBufferSlot = idx;
                return true;
            }
        }
        if (m_BufferSlots.size() < kMaxFrameBufferSlots) {
            const size_t newIdx = m_BufferSlots.size();
            if (EnsureSlotBuffers(newIdx)) {
                m_ActiveBufferSlot = newIdx;
                return true;
            }
        }
        size_t oldestIdx = 0;
        uint64_t oldestVal = std::numeric_limits<uint64_t>::max();
        for (size_t i = 0; i < m_BufferSlots.size(); ++i) {
            const uint64_t v = m_BufferSlots[i].LastUsedToken ? m_BufferSlots[i].LastUsedToken.Value : 0;
            if (v < oldestVal) {
                oldestVal = v;
                oldestIdx = i;
            }
        }
        if (m_BufferSlots[oldestIdx].LastUsedToken &&
            !m_Device->WaitForCompletion(m_BufferSlots[oldestIdx].LastUsedToken)) {
            return false;
        }
        m_Device->PollCompletedSubmissions();
        if (isSlotBusy(m_BufferSlots[oldestIdx])) return false;
        m_ActiveBufferSlot = oldestIdx;
        return true;
    }

    nri::Pipeline* RHIPhysicsDebugRenderer::GetOrCreatePipeline(nri::Format colorFormat,
                                                               nri::Format depthFormat,
                                                               uint8_t sampleCount,
                                                               bool depthTest)
    {
        RHI::RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &m_PipelineLayout;
        gfxDesc.Shaders = { m_VertexShader, m_PixelShader };
        gfxDesc.InputAssembly.Topology = nri::Topology::LINE_LIST;

        gfxDesc.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gfxDesc.Rasterizer.FrontCounterClockwise = false;

        gfxDesc.DepthStencil.DepthTestEnable = depthTest;
        gfxDesc.DepthStencil.DepthWriteEnable = false;
        gfxDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS_EQUAL;
        gfxDesc.DepthStencil.DepthStencilFormat = depthFormat;

        // Line wireframes support alpha blending (for fade-out or transparent debug bounds)
        RHI::RHIBlendAttachmentDesc blendDesc = RHI::RHIBlendAttachmentDesc::AlphaBlend();
        gfxDesc.ColorAttachments = { blendDesc };
        gfxDesc.ColorAttachmentFormats = { colorFormat };
        gfxDesc.SampleCount = sampleCount;

        // Line Vertex Input: POSITION (float3), COLOR (float4)
        gfxDesc.VertexInput.Streams = {
            { 0, sizeof(RHIDebugLineVertex), nri::VertexStreamStepRate::PER_VERTEX }
        };

        gfxDesc.VertexInput.Attributes = {
            { "POSITION", 0, 0, 0,  nri::Format::RGB32_SFLOAT,  0 },
            { "COLOR",    0, 1, 12, nri::Format::RGBA32_SFLOAT, 0 }
        };

        auto& cache = RHI::RHIPipelineCache::Get();
        return cache.GetOrCreateGraphicsPipeline(gfxDesc);
    }

    void RHIPhysicsDebugRenderer::Begin(const glm::vec3& cameraPos,
                                        const glm::mat4& viewProj,
                                        nri::Format colorFormat,
                                        nri::Format depthFormat,
                                        uint8_t sampleCount,
                                        bool depthTest,
                                        float depthBias,
                                        float alphaMultiplier)
    {
        m_InBatch = true;
        m_ActiveConstants.ViewProjection = viewProj;
        m_ActiveConstants.DepthBiasParams = glm::vec4(depthBias, alphaMultiplier, 0.0f, 0.0f);

        m_ActiveColorFormat = colorFormat;
        m_ActiveDepthFormat = depthFormat;
        m_ActiveSampleCount = sampleCount;
        m_ActiveDepthTest = depthTest;

        (void)cameraPos;
        m_DepthTestedVertices.clear();
        m_XRayVertices.clear();
        m_PreparedVertexCount = 0;
        m_PreparedDepthTestedVertexCount = 0;
        m_PreparedXRayVertexCount = 0;
        m_DroppedVertexCount = 0;
        m_DrawCallCount = 0;
        m_FlushedVertexCount = 0;
    }

    bool RHIPhysicsDebugRenderer::UploadPreparedBatch() {
        if (!m_Initialized) return false;

        const uint32_t depthRaw = (static_cast<uint32_t>(m_DepthTestedVertices.size()) / 2u) * 2u;
        const uint32_t xrayRaw = (static_cast<uint32_t>(m_XRayVertices.size()) / 2u) * 2u;
        const uint32_t totalVertices = depthRaw + xrayRaw;
        const uint32_t depthToRender = std::min(depthRaw, MAX_VERTICES_PER_BATCH);
        const uint32_t remaining = MAX_VERTICES_PER_BATCH - depthToRender;
        const uint32_t xrayToRender = std::min(xrayRaw, remaining);
        const uint32_t verticesToRender = depthToRender + xrayToRender;
        m_DroppedVertexCount = totalVertices > MAX_VERTICES_PER_BATCH ? (totalVertices - MAX_VERTICES_PER_BATCH) : 0u;
        m_PreparedDepthTestedVertexCount = depthToRender;
        m_PreparedXRayVertexCount = xrayToRender;
        m_PreparedVertexCount = verticesToRender;
        if (verticesToRender == 0) {
            m_DepthTestedVertices.clear();
            m_XRayVertices.clear();
            return true;
        }

        if (m_ActiveBufferSlot >= m_BufferSlots.size() && !PrepareFrameSlot()) return false;
        auto& activeSlot = m_BufferSlots[m_ActiveBufferSlot];
        if (m_Device && (m_Device->GetResources().IsInUse(activeSlot.ConstantBuffer.AcquireLease()) ||
                         m_Device->GetResources().IsInUse(activeSlot.VertexBuffer.AcquireLease()))) {
            if (!PrepareFrameSlot()) return false;
        }
        auto& slot = m_BufferSlots[m_ActiveBufferSlot];

        // Grow dynamic vertex buffer on demand when scene debug output exceeds the initial 100k capacity.
        if (verticesToRender > slot.VertexCapacity) {
            uint32_t targetCap = slot.VertexCapacity > 0 ? slot.VertexCapacity : INITIAL_VERTEX_CAPACITY;
            while (targetCap < verticesToRender && targetCap < MAX_VERTICES_PER_BATCH) {
                targetCap = (targetCap <= MAX_VERTICES_PER_BATCH / 2u) ? (targetCap * 2u) : MAX_VERTICES_PER_BATCH;
            }
            targetCap = std::clamp(targetCap, verticesToRender, MAX_VERTICES_PER_BATCH);

            slot.VertexBuffer.Shutdown();
            slot.VertexCapacity = 0;
            const uint64_t newVbSize = static_cast<uint64_t>(targetCap) * sizeof(RHIDebugLineVertex);
            if (!slot.VertexBuffer.Init(RHI::RHIBufferDesc::Vertex(
                    newVbSize, RHI::RHIMemoryLocation::HostUpload, "PhysicsDebug_LineVB"))) {
                return false;
            }
            slot.VertexCapacity = targetCap;
        }

        // 1. Upload Constant Buffer before RenderGraph pins the slot for the active pass
        void* cbData = slot.ConstantBuffer.Map(0, sizeof(RHIPhysicsDebugConstants));
        if (!cbData) return false;
        {
            std::memcpy(cbData, &m_ActiveConstants, sizeof(RHIPhysicsDebugConstants));
            slot.ConstantBuffer.Unmap();
        }

        // 2. Upload Dynamic Vertex Buffer (depth-tested segment slice first, then X-Ray slice)
        const uint64_t uploadBytes = verticesToRender * sizeof(RHIDebugLineVertex);
        void* vbData = slot.VertexBuffer.Map(0, uploadBytes);
        if (!vbData) return false;
        {
            auto* dst = static_cast<uint8_t*>(vbData);
            const uint64_t depthBytes = static_cast<uint64_t>(depthToRender) * sizeof(RHIDebugLineVertex);
            if (depthBytes > 0) {
                std::memcpy(dst, m_DepthTestedVertices.data(), depthBytes);
            }
            const uint64_t xrayBytes = static_cast<uint64_t>(xrayToRender) * sizeof(RHIDebugLineVertex);
            if (xrayBytes > 0) {
                std::memcpy(dst + depthBytes, m_XRayVertices.data(), xrayBytes);
            }
            slot.VertexBuffer.Unmap();
        }

        m_DepthTestedVertices.clear();
        m_XRayVertices.clear();
        return true;
    }

    bool RHIPhysicsDebugRenderer::DrawPreparedBatch(RHI::RHICommandBuffer& cmd) {
        if (!m_Initialized) return false;
        const uint32_t depthVertices = m_PreparedDepthTestedVertexCount;
        const uint32_t xrayVertices = m_PreparedXRayVertexCount;
        const uint32_t verticesToRender = m_PreparedVertexCount;
        m_PreparedVertexCount = 0;
        m_PreparedDepthTestedVertexCount = 0;
        m_PreparedXRayVertexCount = 0;
        if (verticesToRender == 0) return true;
        if (m_ActiveBufferSlot >= m_BufferSlots.size()) return false;

        auto& slot = m_BufferSlots[m_ActiveBufferSlot];

        cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m_PipelineLayout);
        nri::Descriptor* cbv = slot.ConstantBuffer.GetCBV();
        cmd.SetRootDescriptor(0, cbv, 0, nri::BindPoint::GRAPHICS);
        cmd.SetVertexBuffer(0, slot.VertexBuffer.GetNative(), 0, sizeof(RHIDebugLineVertex));

        if (depthVertices > 0) {
            nri::Pipeline* depthPso = GetOrCreatePipeline(m_ActiveColorFormat, m_ActiveDepthFormat, m_ActiveSampleCount, true);
            if (!depthPso) return false;
            cmd.SetPipeline(depthPso);
            cmd.Draw(depthVertices, 1, 0, 0);
            m_DrawCallCount++;
            m_FlushedVertexCount += depthVertices;
        }

        if (xrayVertices > 0) {
            nri::Pipeline* xrayPso = GetOrCreatePipeline(m_ActiveColorFormat, m_ActiveDepthFormat, m_ActiveSampleCount, false);
            if (!xrayPso) return false;
            cmd.SetPipeline(xrayPso);
            cmd.Draw(xrayVertices, 1, depthVertices, 0);
            m_DrawCallCount++;
            m_FlushedVertexCount += xrayVertices;
        }

        return cmd.IsRecording();
    }

    bool RHIPhysicsDebugRenderer::Flush(RHI::RHICommandBuffer& cmd) {
        if (!m_Initialized) return false;
        if (m_DepthTestedVertices.empty() && m_XRayVertices.empty()) return true;
        if (!UploadPreparedBatch()) return false;
        return DrawPreparedBatch(cmd);
    }

    bool RHIPhysicsDebugRenderer::RecordPreparedBatch(RHI::RHICommandBuffer& cmd) {
        if (!m_InBatch) return false;
        m_InBatch = false;
        return DrawPreparedBatch(cmd);
    }

    bool RHIPhysicsDebugRenderer::End(RHI::RHICommandBuffer& cmd) {
        if (!m_InBatch) return false;
        const bool result = Flush(cmd);
        m_InBatch = false;
        return result;
    }

    void RHIPhysicsDebugRenderer::Clear() {
        m_DepthTestedVertices.clear();
        m_XRayVertices.clear();
        m_PreparedVertexCount = 0;
        m_PreparedDepthTestedVertexCount = 0;
        m_PreparedXRayVertexCount = 0;
        m_DroppedVertexCount = 0;
    }

#ifdef JPH_DEBUG_RENDERER
    void RHIPhysicsDebugRenderer::DrawLine(JPH::RVec3Arg inFrom, JPH::RVec3Arg inTo, JPH::ColorArg inColor) {
        const float fx = static_cast<float>(inFrom.GetX());
        const float fy = static_cast<float>(inFrom.GetY());
        const float fz = static_cast<float>(inFrom.GetZ());
        const float tx = static_cast<float>(inTo.GetX());
        const float ty = static_cast<float>(inTo.GetY());
        const float tz = static_cast<float>(inTo.GetZ());

        if (std::isnan(fx) || std::isnan(fy) || std::isnan(fz) ||
            std::isnan(tx) || std::isnan(ty) || std::isnan(tz) ||
            std::isinf(fx) || std::isinf(fy) || std::isinf(fz) ||
            std::isinf(tx) || std::isinf(ty) || std::isinf(tz)) {
            return;
        }

        const glm::vec4 col(
            static_cast<float>(inColor.r) / 255.0f,
            static_cast<float>(inColor.g) / 255.0f,
            static_cast<float>(inColor.b) / 255.0f,
            static_cast<float>(inColor.a) / 255.0f
        );

        DrawLineSegment(glm::vec3(fx, fy, fz), glm::vec3(tx, ty, tz), col, m_ActiveDepthTest);
    }

    void RHIPhysicsDebugRenderer::DrawTriangle(JPH::RVec3Arg inV1, JPH::RVec3Arg inV2, JPH::RVec3Arg inV3,
                                               JPH::ColorArg inColor, JPH::DebugRenderer::ECastShadow inCastShadow) {
        (void)inCastShadow;
        DrawLine(inV1, inV2, inColor);
        DrawLine(inV2, inV3, inColor);
        DrawLine(inV3, inV1, inColor);
    }

    void RHIPhysicsDebugRenderer::DrawText3D(JPH::RVec3Arg inPosition, const std::string_view& inString, JPH::ColorArg inColor, float inHeight) {
        (void)inPosition;
        (void)inString;
        (void)inColor;
        (void)inHeight;
    }

    namespace Internal {
        namespace {
            std::mutex s_JoltDebugRendererMutex;
        }

        ScopedJoltSingletonSuspend::ScopedJoltSingletonSuspend()
            : Lock(s_JoltDebugRendererMutex)
            , PrevInstance(JPH::DebugRenderer::sInstance) {
            JPH::DebugRenderer::sInstance = nullptr;
        }

        ScopedJoltSingletonSuspend::~ScopedJoltSingletonSuspend() {
            JPH::DebugRenderer::sInstance = PrevInstance;
        }
    }

    RHIPhysicsDebugRenderer::ScopedJoltBridge::ScopedJoltBridge(RHIPhysicsDebugRenderer& target, const glm::vec3& cameraPos)
        : Internal::ScopedJoltSingletonSuspend()
        , JPH::DebugRendererSimple()
        , m_Target(target) {
        SetCameraPos(JPH::RVec3(cameraPos.x, cameraPos.y, cameraPos.z));
        NextFrame();
    }

    void RHIPhysicsDebugRenderer::ScopedJoltBridge::DrawLine(JPH::RVec3Arg inFrom, JPH::RVec3Arg inTo, JPH::ColorArg inColor) {
        m_Target.DrawLine(inFrom, inTo, inColor);
    }

    void RHIPhysicsDebugRenderer::ScopedJoltBridge::DrawText3D(JPH::RVec3Arg inPosition, const std::string_view& inString, JPH::ColorArg inColor, float inHeight) {
        m_Target.DrawText3D(inPosition, inString, inColor, inHeight);
    }
#endif

    void RHIPhysicsDebugRenderer::DrawLineSegment(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color, bool depthTest) {
        if (m_DepthTestedVertices.size() + m_XRayVertices.size() + 2 > MAX_VERTICES_PER_BATCH) {
            m_DroppedVertexCount += 2u;
            return;
        }
        auto& bucket = depthTest ? m_DepthTestedVertices : m_XRayVertices;
        bucket.push_back({ from, color });
        bucket.push_back({ to, color });
    }

    void RHIPhysicsDebugRenderer::DrawBox(const glm::vec3& min, const glm::vec3& max, const glm::vec4& color, bool depthTest) {
        // 8 Corners of AABB
        glm::vec3 c0(min.x, min.y, min.z);
        glm::vec3 c1(max.x, min.y, min.z);
        glm::vec3 c2(max.x, max.y, min.z);
        glm::vec3 c3(min.x, max.y, min.z);

        glm::vec3 c4(min.x, min.y, max.z);
        glm::vec3 c5(max.x, min.y, max.z);
        glm::vec3 c6(max.x, max.y, max.z);
        glm::vec3 c7(min.x, max.y, max.z);

        // Bottom quad
        DrawLineSegment(c0, c1, color, depthTest);
        DrawLineSegment(c1, c2, color, depthTest);
        DrawLineSegment(c2, c3, color, depthTest);
        DrawLineSegment(c3, c0, color, depthTest);

        // Top quad
        DrawLineSegment(c4, c5, color, depthTest);
        DrawLineSegment(c5, c6, color, depthTest);
        DrawLineSegment(c6, c7, color, depthTest);
        DrawLineSegment(c7, c4, color, depthTest);

        // Vertical pillars
        DrawLineSegment(c0, c4, color, depthTest);
        DrawLineSegment(c1, c5, color, depthTest);
        DrawLineSegment(c2, c6, color, depthTest);
        DrawLineSegment(c3, c7, color, depthTest);
    }

    void RHIPhysicsDebugRenderer::DrawOrientedBox(const glm::mat4& transform, const glm::vec3& halfExtent, const glm::vec4& color, bool depthTest) {
        glm::vec3 corners[8] = {
            glm::vec3(-halfExtent.x, -halfExtent.y, -halfExtent.z),
            glm::vec3( halfExtent.x, -halfExtent.y, -halfExtent.z),
            glm::vec3( halfExtent.x,  halfExtent.y, -halfExtent.z),
            glm::vec3(-halfExtent.x,  halfExtent.y, -halfExtent.z),
            glm::vec3(-halfExtent.x, -halfExtent.y,  halfExtent.z),
            glm::vec3( halfExtent.x, -halfExtent.y,  halfExtent.z),
            glm::vec3( halfExtent.x,  halfExtent.y,  halfExtent.z),
            glm::vec3(-halfExtent.x,  halfExtent.y,  halfExtent.z)
        };

        for (int i = 0; i < 8; ++i) {
            corners[i] = glm::vec3(transform * glm::vec4(corners[i], 1.0f));
        }

        // Bottom
        DrawLineSegment(corners[0], corners[1], color, depthTest);
        DrawLineSegment(corners[1], corners[2], color, depthTest);
        DrawLineSegment(corners[2], corners[3], color, depthTest);
        DrawLineSegment(corners[3], corners[0], color, depthTest);

        // Top
        DrawLineSegment(corners[4], corners[5], color, depthTest);
        DrawLineSegment(corners[5], corners[6], color, depthTest);
        DrawLineSegment(corners[6], corners[7], color, depthTest);
        DrawLineSegment(corners[7], corners[4], color, depthTest);

        // Vertical
        DrawLineSegment(corners[0], corners[4], color, depthTest);
        DrawLineSegment(corners[1], corners[5], color, depthTest);
        DrawLineSegment(corners[2], corners[6], color, depthTest);
        DrawLineSegment(corners[3], corners[7], color, depthTest);
    }

    void RHIPhysicsDebugRenderer::DrawTransform(const glm::mat4& transform, float scale, bool depthTest) {
        glm::vec3 origin = glm::vec3(transform[3]);
        glm::vec3 right  = glm::normalize(glm::vec3(transform[0])) * scale;
        glm::vec3 up     = glm::normalize(glm::vec3(transform[1])) * scale;
        glm::vec3 fwd    = glm::normalize(glm::vec3(transform[2])) * scale;

        DrawLineSegment(origin, origin + right, glm::vec4(1.0f, 0.0f, 0.0f, 1.0f), depthTest); // Red X
        DrawLineSegment(origin, origin + up,    glm::vec4(0.0f, 1.0f, 0.0f, 1.0f), depthTest); // Green Y
        DrawLineSegment(origin, origin + fwd,   glm::vec4(0.0f, 0.5f, 1.0f, 1.0f), depthTest); // Blue Z
    }

    void RHIPhysicsDebugRenderer::DrawCircle(const glm::vec3& center, float radius, const glm::vec3& normal, const glm::vec4& color, int segments, bool depthTest) {
        if (segments < 3) segments = 3;

        glm::vec3 n = glm::normalize(normal);
        glm::vec3 tangent = (std::abs(n.y) < 0.999f) ? glm::cross(n, glm::vec3(0.0f, 1.0f, 0.0f)) : glm::cross(n, glm::vec3(1.0f, 0.0f, 0.0f));
        tangent = glm::normalize(tangent);
        glm::vec3 bitangent = glm::normalize(glm::cross(n, tangent));

        float angleStep = 6.2831853f / static_cast<float>(segments);
        glm::vec3 prevPoint = center + (tangent * std::cos(0.0f) + bitangent * std::sin(0.0f)) * radius;

        for (int i = 1; i <= segments; ++i) {
            float angle = static_cast<float>(i) * angleStep;
            glm::vec3 currentPoint = center + (tangent * std::cos(angle) + bitangent * std::sin(angle)) * radius;
            DrawLineSegment(prevPoint, currentPoint, color, depthTest);
            prevPoint = currentPoint;
        }
    }

    void RHIPhysicsDebugRenderer::DrawSphere(const glm::vec3& center, float radius, const glm::vec4& color, int segments, bool depthTest) {
        DrawCircle(center, radius, glm::vec3(1.0f, 0.0f, 0.0f), color, segments, depthTest);
        DrawCircle(center, radius, glm::vec3(0.0f, 1.0f, 0.0f), color, segments, depthTest);
        DrawCircle(center, radius, glm::vec3(0.0f, 0.0f, 1.0f), color, segments, depthTest);
    }

    void RHIPhysicsDebugRenderer::DrawRay(const glm::vec3& origin, const glm::vec3& direction, float length, const glm::vec4& color, bool depthTest) {
        glm::vec3 end = origin + glm::normalize(direction) * length;
        DrawLineSegment(origin, end, color, depthTest);
    }

}
