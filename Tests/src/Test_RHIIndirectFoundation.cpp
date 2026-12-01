#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/RHI/RHIIndirectCommandBatch.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <NRI.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace Kite;
using namespace Kite::RHI;

namespace {

    struct IndirectVertex {
        float X, Y;
        float R, G, B, A;
    };

    struct ComputeGenConstants {
        uint32_t RequestedDraws;
        uint32_t MaxCap;
        uint32_t ArgCapacity;
        uint32_t StartIndexOffset;
        uint32_t PatchOffset;
        uint32_t Pad[3];
    };

    constexpr uint32_t kTargetWidth = 256;
    constexpr uint32_t kTargetHeight = 256;
    constexpr uint32_t kMaxFixtureQuads = 8;

    static_assert(sizeof(nri::DrawIndexedDesc) == 20, "nri::DrawIndexedDesc must be 20 bytes");
    static_assert(sizeof(nri::DrawDesc) == 16, "nri::DrawDesc must be 16 bytes");
    static_assert(sizeof(nri::DispatchDesc) == 12, "nri::DispatchDesc must be 12 bytes");
    static_assert(sizeof(nri::DrawMeshTasksDesc) == 12);
    static_assert(offsetof(nri::DrawIndexedDesc, indexNum) == 0);
    static_assert(offsetof(nri::DrawIndexedDesc, instanceNum) == 4);
    static_assert(offsetof(nri::DrawIndexedDesc, baseIndex) == 8);
    static_assert(offsetof(nri::DrawIndexedDesc, baseVertex) == 12);
    static_assert(offsetof(nri::DrawIndexedDesc, baseInstance) == 16);

    bool Check(bool cond, const char* msg, int line) {
        if (!cond) {
            std::cerr << "[RHI INDIRECT TEST FAIL] " << msg << " (line " << line << ")\n";
            return false;
        }
        return true;
    }

#define IND_CHECK(cond, msg) \
    do { \
        if (!Check((cond), (msg), __LINE__)) { \
            return false; \
        } \
    } while (0)

    const char* kPrepareArgsHLSL = R"(
struct DrawIndexedCommand {
    uint indexNum;
    uint instanceNum;
    uint baseIndex;
    int baseVertex;
    uint baseInstance;
};

#if defined(__spirv__)
struct GenConstants_t {
    uint RequestedDraws;
    uint MaxCap;
    uint ArgCapacity;
    uint StartIndexOffset;
    uint PatchOffset;
    uint3 Pad;
};
[[vk::push_constant]] GenConstants_t GenConstants;
#define RequestedDraws (GenConstants.RequestedDraws)
#define MaxCap (GenConstants.MaxCap)
#define ArgCapacity (GenConstants.ArgCapacity)
#define StartIndexOffset (GenConstants.StartIndexOffset)
#define PatchOffset (GenConstants.PatchOffset)
#else
cbuffer GenConstants : register(b0, space0) {
    uint RequestedDraws;
    uint MaxCap;
    uint ArgCapacity;
    uint StartIndexOffset;
    uint PatchOffset;
    uint3 Pad;
};
#endif

RWStructuredBuffer<DrawIndexedCommand> g_Args : register(u0, space1);
RWStructuredBuffer<uint> g_Count : register(u0, space2);

[numthreads(64, 1, 1)]
void PrepareArgsCS(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx == 0) {
        g_Count[0] = RequestedDraws;
    }
    if (idx < ArgCapacity) {
        DrawIndexedCommand cmd;
        if (idx < RequestedDraws && idx < MaxCap) {
            cmd.indexNum = 6;
            cmd.instanceNum = 1;
            cmd.baseIndex = StartIndexOffset + idx * 6;
            cmd.baseVertex = 0;
            cmd.baseInstance = PatchOffset + idx;
        } else {
            cmd.indexNum = 6;
            cmd.instanceNum = 0;
            cmd.baseIndex = 0;
            cmd.baseVertex = 0;
            cmd.baseInstance = 0;
        }
        g_Args[idx] = cmd;
    }
}
)";

    const char* kPatchArgsHLSL = R"(
struct DrawIndexedCommand {
    uint indexNum;
    uint instanceNum;
    uint baseIndex;
    int baseVertex;
    uint baseInstance;
};

#if defined(__spirv__)
struct PatchParams_t {
    uint RequestedDraws;
    uint MaxCap;
    uint ArgCapacity;
    uint StartIndexOffset;
    uint PatchOffset;
    uint3 Pad;
};
[[vk::push_constant]] PatchParams_t PatchParams;
#define RequestedDraws (PatchParams.RequestedDraws)
#define MaxCap (PatchParams.MaxCap)
#define ArgCapacity (PatchParams.ArgCapacity)
#define StartIndexOffset (PatchParams.StartIndexOffset)
#define PatchOffset (PatchParams.PatchOffset)
#else
cbuffer PatchParams : register(b0, space0) {
    uint RequestedDraws;
    uint MaxCap;
    uint ArgCapacity;
    uint StartIndexOffset;
    uint PatchOffset;
    uint3 Pad;
};
#endif

RWStructuredBuffer<DrawIndexedCommand> g_Args : register(u0, space1);
RWStructuredBuffer<uint> g_Count : register(u0, space2);

[numthreads(64, 1, 1)]
void PatchArgsCS(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx == 0) {
        uint c = g_Count[0];
        if (c > MaxCap) {
            c = MaxCap;
        }
        g_Count[0] = c;
    }
    if (idx < ArgCapacity) {
        DrawIndexedCommand cmd = g_Args[idx];
        if (cmd.instanceNum > 0 && cmd.baseInstance >= PatchOffset) {
            cmd.baseInstance -= PatchOffset;
        }
        g_Args[idx] = cmd;
    }
}
)";

    const char* kQuadGraphicsHLSL = R"(
struct VSIn {
    float2 Pos : POSITION;
    float4 Color : COLOR0;
};

struct VSOut {
    float4 Position : SV_Position;
    float4 Color : COLOR0;
};

VSOut VSMain(VSIn input) {
    VSOut o;
    o.Position = float4(input.Pos, 0.0f, 1.0f);
    o.Color = input.Color;
    return o;
}

float4 PSMain(VSOut input) : SV_Target0 {
    return input.Color;
}
)";

    std::vector<uint8_t> ReadbackTargetRGBA8(RHITexture& tex) {
        auto& device = RHIDevice::Get();
        const auto& limits = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice());
        const uint32_t rowAlign = std::max<uint32_t>(1u, limits.memoryAlignment.uploadBufferTextureRow);
        const uint32_t sliceAlign = std::max<uint32_t>(1u, limits.memoryAlignment.uploadBufferTextureSlice);
        const uint32_t rawRow = tex.GetWidth() * 4u;
        const uint32_t rowPitch = ((rawRow + rowAlign - 1u) / rowAlign) * rowAlign;
        const uint32_t rawSlice = rowPitch * tex.GetHeight();
        const uint32_t slicePitch = ((rawSlice + sliceAlign - 1u) / sliceAlign) * sliceAlign;

        RHIBufferDesc rbDesc;
        rbDesc.Size = slicePitch;
        rbDesc.Usage = RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "IndirectTestTargetReadback";
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return {};

        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = slicePitch;
        nri::TextureRegionDesc region{};
        region.width = static_cast<uint16_t>(tex.GetWidth());
        region.height = static_cast<uint16_t>(tex.GetHeight());
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};

        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return {};
        std::vector<uint8_t> pixels(static_cast<size_t>(tex.GetWidth()) * tex.GetHeight() * 4u);
        for (uint32_t y = 0; y < tex.GetHeight(); ++y) {
            std::memcpy(pixels.data() + static_cast<size_t>(y) * rawRow,
                        mapped + static_cast<size_t>(y) * rowPitch,
                        rawRow);
        }
        rb.Unmap();
        return pixels;
    }

    template <typename T>
    bool ReadbackBuffer(RHIBuffer& src, std::vector<T>& outData) {
        auto& device = RHIDevice::Get();
        const uint64_t bytes = src.GetSize();
        if (bytes == 0 || (bytes % sizeof(T)) != 0) return false;

        RHIBufferDesc rbDesc;
        rbDesc.Size = bytes;
        rbDesc.Usage = RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "IndirectTestBufferReadback";
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
        cmd.CopyBuffer(*rb.GetNative(), 0, *src.GetNative(), 0, bytes);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outData.resize(static_cast<size_t>(bytes / sizeof(T)));
        std::memcpy(outData.data(), mapped, static_cast<size_t>(bytes));
        rb.Unmap();
        return true;
    }

    bool VerifyMeshTasks(RHITexture& target, const std::vector<uint8_t>& indexedPixels,
                         RHIShaderFormat format, const RHIShaderBytecode& indexedVS,
                         const RHIShaderBytecode& pixelShader,
                         RHIShaderBytecode* outTask = nullptr,
                         RHIShaderBytecode* outMesh = nullptr) {
        constexpr const char* source = R"(
struct Payload { float4 Color; };
struct Vertex { float4 Position : SV_Position; float4 Color : COLOR0; };
groupshared Payload g_Payload;

[numthreads(32, 1, 1)]
void TaskMain(uint thread : SV_GroupIndex) {
    if (thread == 0) g_Payload.Color = float4(1, 0, 0, 1);
    DispatchMesh(1, 1, 1, g_Payload);
}

[numthreads(32, 1, 1)]
[outputtopology("triangle")]
void MeshMain(uint thread : SV_GroupIndex, in payload Payload task,
              out vertices Vertex vertices[4], out indices uint3 triangles[2]) {
    SetMeshOutputCounts(4, 2);
    const float2 corners[4] = {float2(-0.90, 0.12), float2(-0.52, 0.12),
                               float2(-0.52, 0.82), float2(-0.90, 0.82)};
    if (thread < 4) {
        vertices[thread].Position = float4(corners[thread], 0, 1);
        vertices[thread].Color = task.Color;
    }
    if (thread == 0) triangles[0] = uint3(0, 1, 2);
    if (thread == 1) triangles[1] = uint3(0, 2, 3);
}
)";
        auto compile = [&](RHIShaderStage stage, const char* entry) {
            RHIShaderCompileDesc desc;
            desc.Source = source;
            desc.Stage = stage;
            desc.EntryPoint = entry;
            desc.Format = format;
            return RHIShaderCompiler::Get().Compile(desc);
        };
        const auto task = compile(RHIShaderStage::Task, "TaskMain");
        const auto mesh = compile(RHIShaderStage::Mesh, "MeshMain");
        IND_CHECK(task.Success && mesh.Success, "Task and mesh shader compilation");
        IND_CHECK(task.Reflection.Stage == RHIShaderStage::Task && mesh.Reflection.Stage == RHIShaderStage::Mesh &&
                  task.Reflection.ThreadGroupSizeX == 32 && mesh.Reflection.ThreadGroupSizeX == 32,
                  "Reflected distinct task and mesh stages and workgroup sizes");
        if (outTask) *outTask = task.Bytecode;
        if (outMesh) *outMesh = mesh.Bytecode;

        auto& device = RHIDevice::Get();
        const auto& caps = device.GetCapabilities();
        if (!caps.SupportsMeshShaderInterface) {
            RHICommandBuffer cmd;
            IND_CHECK(cmd.Init() && cmd.Begin() && !cmd.DrawMeshTasks(1), "Reject native mesh dispatch on unsupported device");
            std::cout << "  [M23-H2.1] Native mesh unavailable; indexed reference rendered\n";
            return true;
        }

        RHIPipelineLayout layout;
        nri::PipelineLayoutDesc nativeLayout{};
        nativeLayout.shaderStages = nri::StageBits::TASK_SHADER | nri::StageBits::MESH_SHADER | nri::StageBits::FRAGMENT_SHADER;
        IND_CHECK(layout.Init(nativeLayout), "Task/mesh pipeline layout");
        RHIGraphicsPipelineDesc pipelineDesc;
        pipelineDesc.Layout = &layout;
        pipelineDesc.Shaders = { task.Bytecode, mesh.Bytecode, pixelShader };
        pipelineDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        pipelineDesc.DepthStencil.DepthTestEnable = false;
        pipelineDesc.DepthStencil.DepthWriteEnable = false;
        pipelineDesc.ColorAttachmentFormats = { nri::Format::RGBA8_UNORM };

        auto& pipelines = RHIPipelineCache::Get();
        auto mixed = pipelineDesc;
        mixed.Shaders.push_back(indexedVS);
        IND_CHECK(!pipelines.GetOrCreateGraphicsPipeline(mixed), "Reject mesh pipeline with a vertex stage");
        mixed = pipelineDesc;
        mixed.Shaders.erase(mixed.Shaders.begin() + 1);
        IND_CHECK(!pipelines.GetOrCreateGraphicsPipeline(mixed), "Reject standalone task shader");
        auto* pipeline = pipelines.GetOrCreateGraphicsPipeline(pipelineDesc);
        IND_CHECK(pipeline, "Create native task/mesh graphics pipeline");

        constexpr nri::DrawMeshTasksDesc meshArgs[] = {{0, 1, 1}, {1, 1, 1}};
        constexpr uint32_t meshCount[] = {0, 1};
        RHIBufferDesc argDesc{};
        argDesc.Usage = RHIBufferUsage::Argument;
        argDesc.Size = sizeof(meshArgs);
        RHIBuffer args, count;
        IND_CHECK(args.Init(argDesc, meshArgs), "Mesh argument buffer");
        argDesc.Size = sizeof(meshCount);
        IND_CHECK(count.Init(argDesc, meshCount), "Mesh indirect count buffer");
        {
            RHICommandBuffer cmd;
            IND_CHECK(cmd.Init() && cmd.Begin() && !cmd.DrawMeshTasksIndirect(args, 0u),
                      "Reject mesh indirect without graph access validation");
        }

        const uint32_t modes = caps.SupportsDrawIndirectCount ? 3u : 2u;
        for (uint32_t mode = 0; mode < modes; ++mode) {
            RHICommandBuffer cmd;
            IND_CHECK(cmd.Init() && cmd.Begin(), "Begin mesh pass commands");
            RenderGraph graph;
            const auto rt = graph.Import("MeshRT", target.GetNative(), false);
            graph.AddPass("MeshTasks", {
                { rt, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write,
                  RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
            });
            IND_CHECK(graph.DeclareBuffer("MeshTasks", args.AcquireLease(), RHIAccess::ArgumentBuffer),
                      "Declare mesh indirect arguments");
            if (mode == 2) {
                IND_CHECK(graph.DeclareBuffer("MeshTasks", count.AcquireLease(), RHIAccess::ArgumentBuffer),
                          "Declare mesh indirect count");
            }
            IND_CHECK(graph.Compile(true) && graph.BeginPass("MeshTasks", cmd), "Begin mesh render graph pass");
            nri::AttachmentDesc color{};
            color.descriptor = target.GetRTV();
            color.clearValue.color.f = { 0.08f, 0.08f, 0.12f, 1.0f };
            color.loadOp = nri::LoadOp::CLEAR;
            color.storeOp = nri::StoreOp::STORE;
            nri::RenderingDesc rendering{};
            rendering.colors = &color;
            rendering.colorNum = 1;
            cmd.BeginRendering(rendering);
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, layout);
            cmd.SetPipeline(pipeline);
            cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(kTargetWidth), static_cast<float>(kTargetHeight), 0.0f, 1.0f });
            cmd.SetScissor({ 0, 0, kTargetWidth, kTargetHeight });
            IND_CHECK(!cmd.DrawMeshTasks(UINT32_MAX), "Reject direct mesh task count outside device limits");
            IND_CHECK(!cmd.DrawMeshTasksIndirect(args, 2) && !cmd.DrawMeshTasksIndirect(args, sizeof(meshArgs)),
                      "Reject misaligned and out-of-range mesh arguments");
            if (mode == 0) {
                IND_CHECK(cmd.DrawMeshTasks(1), "Record direct task/mesh command");
            } else {
                IND_CHECK(cmd.DrawMeshTasksIndirect(args, sizeof(nri::DrawMeshTasksDesc), 1, sizeof(nri::DrawMeshTasksDesc),
                                                    mode == 2 ? &count : nullptr, mode == 2 ? sizeof(uint32_t) : 0),
                          "Record mesh indirect command at nonzero argument offset");
            }
            cmd.EndRendering();
            graph.EndRecording();
            IND_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Submit and drain mesh commands");
            IND_CHECK(ReadbackTargetRGBA8(target) == indexedPixels, "Mesh raster matches indexed reference byte-for-byte");
        }
        std::cout << "  [M23-H2.1] Reflected task/mesh stages and matched indexed raster in "
                  << modes << " direct/fixed/count modes\n";
        return true;
    }

    bool RunAllTests(RHIType backend) {
        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc;
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableNRIValidation = true;
        devDesc.EnableValidation = RHIDevice::IsGraphicsAPIValidationAvailable(backend);

        IND_CHECK(device.Init(devDesc), "Initialized strict physical RHI device");
        IND_CHECK(device.GetBackend() == backend && !device.IsSoftwareAdapter(), "Active backend matches strict non-software hardware");

        const auto& caps = device.GetCapabilities();
        std::cout << "  [RHIIndirect] Backend=" << RHITypeToString(backend)
                  << " Adapter='" << caps.AdapterName << "'"
                  << " SupportsDrawIndirectCount=" << (caps.SupportsDrawIndirectCount ? "true" : "false")
                  << " MaxDrawIndirectCount=" << caps.MaxDrawIndirectCount << "\n";
        IND_CHECK(caps.SupportsComputeShaders, "Device supports Compute shaders");
        IND_CHECK(caps.MaxDrawIndirectCount >= 16u, "Device reports valid MaxDrawIndirectCount");

        auto& compiler = RHIShaderCompiler::Get();
        IND_CHECK(compiler.Init(), "Initialized DXC shader compiler");
        const RHIShaderFormat fmt = (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;

        auto compile = [&](const char* src, const char* entry, RHIShaderStage stage, RHIShaderBytecode& out) -> bool {
            RHIShaderCompileDesc cd;
            cd.Source = src;
            cd.EntryPoint = entry;
            cd.Stage = stage;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            auto res = compiler.Compile(cd);
            if (!res.Success) {
                std::cerr << "[ShaderCompileError] " << entry << ": " << res.ErrorMessage << "\n";
                return false;
            }
            out = std::move(res.Bytecode);
            return out.IsValid();
        };

        RHIShaderBytecode prepareCS, patchCS, quadVS, quadPS;
        IND_CHECK(compile(kPrepareArgsHLSL, "PrepareArgsCS", RHIShaderStage::Compute, prepareCS), "Compiled PrepareArgsCS");
        IND_CHECK(compile(kPatchArgsHLSL, "PatchArgsCS", RHIShaderStage::Compute, patchCS), "Compiled PatchArgsCS");
        IND_CHECK(compile(kQuadGraphicsHLSL, "VSMain", RHIShaderStage::Vertex, quadVS), "Compiled VSMain");
        IND_CHECK(compile(kQuadGraphicsHLSL, "PSMain", RHIShaderStage::Fragment, quadPS), "Compiled PSMain");

        // Compute pipeline layout: b0 root constants (space0), u0 RWStructuredBuffer<DrawIndexedCommand> (space1), u0 RWStructuredBuffer<uint> (space2)
        RHIPipelineLayout computeLayout;
        {
            nri::RootConstantDesc rc{};
            rc.registerIndex = 0;
            rc.size = sizeof(ComputeGenConstants);
            rc.shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorRangeDesc rangeArgs{};
            rangeArgs.baseRegisterIndex = 0;
            rangeArgs.descriptorNum = 1;
            rangeArgs.descriptorType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER;
            rangeArgs.shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorRangeDesc rangeCount{};
            rangeCount.baseRegisterIndex = 0;
            rangeCount.descriptorNum = 1;
            rangeCount.descriptorType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER;
            rangeCount.shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorSetDesc setsDesc[2]{};
            setsDesc[0].registerSpace = 1;
            setsDesc[0].ranges = &rangeArgs;
            setsDesc[0].rangeNum = 1;
            setsDesc[1].registerSpace = 2;
            setsDesc[1].ranges = &rangeCount;
            setsDesc[1].rangeNum = 1;

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0;
            pl.rootConstants = &rc;
            pl.rootConstantNum = 1;
            pl.descriptorSets = setsDesc;
            pl.descriptorSetNum = 2;
            pl.shaderStages = nri::StageBits::COMPUTE_SHADER;
            IND_CHECK(computeLayout.Init(pl), "Initialized compute pipeline layout");
        }

        nri::Pipeline* preparePSO = nullptr;
        nri::Pipeline* patchPSO = nullptr;
        {
            RHIComputePipelineDesc d1{ &computeLayout, prepareCS };
            preparePSO = RHIPipelineCache::Get().GetOrCreateComputePipeline(d1);
            RHIComputePipelineDesc d2{ &computeLayout, patchCS };
            patchPSO = RHIPipelineCache::Get().GetOrCreateComputePipeline(d2);
            IND_CHECK(preparePSO != nullptr && patchPSO != nullptr, "Created PrepareArgsCS and PatchArgsCS pipelines");
        }

        // Graphics pipeline layout + PSO for colored quad rendering
        RHIPipelineLayout gfxLayout;
        {
            nri::PipelineLayoutDesc pl{};
            pl.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
            IND_CHECK(gfxLayout.Init(pl), "Initialized graphics pipeline layout");
        }

        nri::Pipeline* gfxPSO = nullptr;
        {
            RHIGraphicsPipelineDesc gDesc;
            gDesc.Layout = &gfxLayout;
            gDesc.Shaders = { quadVS, quadPS };
            gDesc.Rasterizer.CullMode = nri::CullMode::NONE;
            gDesc.DepthStencil.DepthTestEnable = false;
            gDesc.DepthStencil.DepthWriteEnable = false;
            gDesc.DepthStencil.DepthStencilFormat = nri::Format::UNKNOWN;
            gDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
            gDesc.ColorAttachmentFormats = { nri::Format::RGBA8_UNORM };

            gDesc.VertexInput.Streams = { { 0, sizeof(IndirectVertex), nri::VertexStreamStepRate::PER_VERTEX } };
            gDesc.VertexInput.Attributes = {
                { "POSITION", 0, 0, static_cast<uint32_t>(offsetof(IndirectVertex, X)), nri::Format::RG32_SFLOAT, 0 },
                { "COLOR",    0, 1, static_cast<uint32_t>(offsetof(IndirectVertex, R)), nri::Format::RGBA32_SFLOAT, 0 }
            };
            gfxPSO = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gDesc);
            IND_CHECK(gfxPSO != nullptr, "Created graphics PSO");
        }

        // Build vertex & index buffers for 8 non-overlapping colored quads in NDC
        std::vector<IndirectVertex> vertices;
        std::vector<uint32_t> indices;
        const std::array<std::array<float, 3>, 8> palette = {{
            { 1.0f, 0.0f, 0.0f },
            { 0.0f, 1.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f },
            { 1.0f, 1.0f, 0.0f },
            { 1.0f, 0.0f, 1.0f },
            { 0.0f, 1.0f, 1.0f },
            { 1.0f, 0.5f, 0.0f },
            { 0.5f, 0.0f, 1.0f }
        }};
        for (uint32_t i = 0; i < kMaxFixtureQuads; ++i) {
            const uint32_t col = i % 4u;
            const uint32_t row = i / 4u;
            const float x0 = -0.90f + static_cast<float>(col) * 0.45f;
            const float x1 = x0 + 0.38f;
            const float y0 = (row == 0) ? 0.12f : -0.82f;
            const float y1 = y0 + 0.70f;
            const auto& c = palette[i];
            const uint32_t baseV = static_cast<uint32_t>(vertices.size());
            vertices.push_back({ x0, y0, c[0], c[1], c[2], 1.0f });
            vertices.push_back({ x1, y0, c[0], c[1], c[2], 1.0f });
            vertices.push_back({ x1, y1, c[0], c[1], c[2], 1.0f });
            vertices.push_back({ x0, y1, c[0], c[1], c[2], 1.0f });
            indices.push_back(baseV + 0); indices.push_back(baseV + 1); indices.push_back(baseV + 2);
            indices.push_back(baseV + 0); indices.push_back(baseV + 2); indices.push_back(baseV + 3);
        }

        RHIBuffer vb, ib;
        IND_CHECK(vb.Init(RHIBufferDesc::Vertex(vertices.size() * sizeof(IndirectVertex), RHIMemoryLocation::Device), vertices.data()), "Initialized device VB");
        IND_CHECK(ib.Init(RHIBufferDesc::Index(indices.size() * sizeof(uint32_t), RHIMemoryLocation::Device), indices.data()), "Initialized device IB");

        RHITexture indirectTarget, directTarget;
        IND_CHECK(indirectTarget.Init(RHITextureDesc::RenderTarget2D(kTargetWidth, kTargetHeight, RHITextureFormat::RGBA8_UNORM, "IndirectRT")) &&
                  directTarget.Init(RHITextureDesc::RenderTarget2D(kTargetWidth, kTargetHeight, RHITextureFormat::RGBA8_UNORM, "DirectRT")),
                  "Initialized RGBA8 render targets");

        // Helper: render reference directly using DrawIndexed
        auto renderDirectReference = [&](uint32_t drawCount, std::vector<uint8_t>& outPixels) -> bool {
            RHICommandBuffer cmd;
            IND_CHECK(cmd.Init() && cmd.Begin(), "Direct ref cmd begin");
            {
                RenderGraph graph;
                const auto rtId = graph.Import("DirectRT", directTarget.GetNative(), false);
                graph.AddPass("DirectRender", {
                    { rtId, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
                });
                IND_CHECK(graph.DeclareBuffer("DirectRender", vb.AcquireLease(), RHIAccess::VertexBuffer), "Direct VB declare");
                IND_CHECK(graph.DeclareBuffer("DirectRender", ib.AcquireLease(), RHIAccess::IndexBuffer), "Direct IB declare");
                IND_CHECK(graph.Compile(true) && graph.BeginPass("DirectRender", cmd), "Direct graph compile+begin");

                nri::AttachmentDesc color{};
                color.descriptor = directTarget.GetRTV();
                color.clearValue.color.f = { 0.08f, 0.08f, 0.12f, 1.0f };
                color.loadOp = nri::LoadOp::CLEAR;
                color.storeOp = nri::StoreOp::STORE;
                nri::RenderingDesc rd{};
                rd.colors = &color;
                rd.colorNum = 1;
                cmd.BeginRendering(rd);
                cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, gfxLayout);
                cmd.SetPipeline(gfxPSO);
                cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(kTargetWidth), static_cast<float>(kTargetHeight), 0.0f, 1.0f });
                cmd.SetScissor({ 0, 0, kTargetWidth, kTargetHeight });
                cmd.SetVertexBuffer(0, vb, 0, sizeof(IndirectVertex));
                cmd.SetIndexBuffer(ib, 0, nri::IndexType::UINT32);
                for (uint32_t i = 0; i < drawCount; ++i) {
                    cmd.DrawIndexed(6u, 1u, i * 6u, 0, i);
                }
                cmd.EndRendering();
                graph.EndRecording();
            }
            IND_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Direct ref submit");
            outPixels = ReadbackTargetRGBA8(directTarget);
            IND_CHECK(outPixels.size() == kTargetWidth * kTargetHeight * 4u, "Direct ref readback non-empty");
            return true;
        };

        std::vector<uint8_t> meshReference;
        RHIShaderBytecode taskShaderForFaultCheck, meshShaderForFaultCheck;
        IND_CHECK(renderDirectReference(1, meshReference) &&
                  VerifyMeshTasks(indirectTarget, meshReference, fmt, quadVS, quadPS,
                                  &taskShaderForFaultCheck, &meshShaderForFaultCheck),
                  "Task/mesh foundation");

        // -----------------------------------------------------------------
        // Test 1: Negative safety checks for RecordDrawIndexedIndirect
        // -----------------------------------------------------------------
        {
            RHIIndirectCommandBatch negBatch;
            RHIIndirectCommandBatchDesc bDesc;
            bDesc.MaxDrawCount = 4;
            bDesc.FrameSlotCount = 1;
            bDesc.RequestedMode = RHIIndirectCountMode::FixedCount;
            IND_CHECK(negBatch.Init(bDesc), "Initialized negative-check batch");

            // 1a: Recording without RenderGraph / AccessValidator must fail
            {
                RHICommandBuffer cmd;
                IND_CHECK(cmd.Init() && cmd.Begin(), "1a cmd begin");
                IND_CHECK(!cmd.RecordDrawIndexedIndirect(*negBatch.GetArgumentBuffer(0), 0, 1, sizeof(nri::DrawIndexedDesc), nullptr, 0),
                          "Reject RecordDrawIndexedIndirect without active RenderGraph AccessValidator");
            }

            // 1b: Recording on a buffer declared ONLY as ShaderResourceRead (not ArgumentBuffer) must fail and abandon recording
            {
                RHICommandBuffer cmd;
                IND_CHECK(cmd.Init() && cmd.Begin(), "1b cmd begin");
                RenderGraph graph;
                const auto rtId = graph.Import("IndirectRT", indirectTarget.GetNative(), false);
                graph.AddPass("MissingArgDeclare", {
                    { rtId, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
                });
                IND_CHECK(graph.DeclareBuffer("MissingArgDeclare", negBatch.AcquireArgumentLease(0), RHIAccess::ShaderResourceRead),
                          "Declare argument buffer only as SRV");
                IND_CHECK(graph.Compile(true) && graph.BeginPass("MissingArgDeclare", cmd), "Begin MissingArgDeclare pass");
                IND_CHECK(!cmd.RecordDrawIndexedIndirect(*negBatch.GetArgumentBuffer(0), 0, 1, sizeof(nri::DrawIndexedDesc), nullptr, 0),
                          "Reject RecordDrawIndexedIndirect when buffer was not declared as ArgumentBuffer");
                IND_CHECK(!cmd.IsRecording() && !cmd.End(), "Undeclared indirect argument invalidates command buffer cleanly");
            }

            // 1c: Recording on a buffer still in ShaderResourceStorage (UAV write, NOT transitioned to ArgumentBuffer) must fail
            {
                RHICommandBuffer cmd;
                IND_CHECK(cmd.Init() && cmd.Begin(), "1c cmd begin");
                RenderGraph graph;
                graph.AddPass("WrongUavPass", {});
                IND_CHECK(graph.DeclareBuffer("WrongUavPass", negBatch.AcquireArgumentLease(0),
                                              RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false),
                          "Declare argument buffer as UAV write");
                IND_CHECK(graph.Compile(true) && graph.BeginPass("WrongUavPass", cmd), "Begin WrongUavPass");
                IND_CHECK(!cmd.RecordDrawIndexedIndirect(*negBatch.GetArgumentBuffer(0), 0, 1, sizeof(nri::DrawIndexedDesc), nullptr, 0),
                          "Reject RecordDrawIndexedIndirect while buffer state is writable UAV");
            }

            // 1d: Alignment and out-of-bounds offset checks must fail
            {
                RHICommandBuffer cmd;
                IND_CHECK(cmd.Init() && cmd.Begin(), "1d cmd begin");
                RenderGraph graph;
                graph.AddPass("BoundsPass", {});
                IND_CHECK(graph.DeclareBuffer("BoundsPass", negBatch.AcquireArgumentLease(0), RHIAccess::ArgumentBuffer), "Declare arg");
                IND_CHECK(graph.Compile(true) && graph.BeginPass("BoundsPass", cmd), "Begin BoundsPass");
                IND_CHECK(!cmd.RecordDrawIndexedIndirect(*negBatch.GetArgumentBuffer(0), 2, 1, sizeof(nri::DrawIndexedDesc), nullptr, 0),
                          "Reject misaligned argOffset=2");
                IND_CHECK(!cmd.RecordDrawIndexedIndirect(*negBatch.GetArgumentBuffer(0), 0, 1, 16, nullptr, 0),
                          "Reject stride < 20");
                IND_CHECK(!cmd.RecordDrawIndexedIndirect(*negBatch.GetArgumentBuffer(0), 0, 8, sizeof(nri::DrawIndexedDesc), nullptr, 0),
                          "Reject maxDrawNum exceeding buffer size");
                graph.EndRecording();
            }
        }

        // Helper: run Compute(PrepareArgsCS -> PatchArgsCS UAV->UAV) + RenderGraph IndirectRender for a batch slot
        auto recordIndirectPipeline = [&](RHICommandBuffer& cmd,
                                          RHIDescriptorPool& pool,
                                          nri::DescriptorSet* argSet,
                                          nri::DescriptorSet* countSet,
                                          RHIIndirectCommandBatch& batch,
                                          uint32_t slotIndex,
                                          uint32_t requestedDraws,
                                          uint32_t maxCap,
                                          uint32_t patchOffset) -> bool {
            RenderGraph graph;
            const auto rtId = graph.Import("IndirectRT", indirectTarget.GetNative(), false);
            auto argLease = batch.AcquireArgumentLease(slotIndex);
            auto countLease = batch.AcquireCountLease(slotIndex);

            graph.AddPass("PrepareIndirect", {});
            IND_CHECK(graph.DeclareBuffer("PrepareIndirect", argLease, RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false),
                      "PrepareIndirect declare arg UAV write");
            IND_CHECK(graph.DeclareBuffer("PrepareIndirect", countLease, RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false),
                      "PrepareIndirect declare count UAV write");

            graph.AddPass("PatchIndirect", {});
            IND_CHECK(graph.DeclareBuffer("PatchIndirect", argLease, RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true),
                      "PatchIndirect declare arg UAV readwrite (proves UAV->UAV)");
            IND_CHECK(graph.DeclareBuffer("PatchIndirect", countLease, RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true),
                      "PatchIndirect declare count UAV readwrite (proves UAV->UAV)");

            graph.AddPass("IndirectRender", {
                { rtId, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
            });
            IND_CHECK(graph.DeclareBuffer("IndirectRender", vb.AcquireLease(), RHIAccess::VertexBuffer), "IndirectRender VB declare");
            IND_CHECK(graph.DeclareBuffer("IndirectRender", ib.AcquireLease(), RHIAccess::IndexBuffer), "IndirectRender IB declare");
            IND_CHECK(graph.DeclareBuffer("IndirectRender", argLease, RHIAccess::ArgumentBuffer), "IndirectRender arg ArgumentBuffer declare");
            if (batch.UsesHardwareCountBuffer()) {
                IND_CHECK(graph.DeclareBuffer("IndirectRender", countLease, RHIAccess::ArgumentBuffer), "IndirectRender count ArgumentBuffer declare");
            }

            IND_CHECK(graph.Compile(true), ("Compile indirect RenderGraph failed: " + graph.GetError()).c_str());

            // Pass 1: PrepareIndirect
            IND_CHECK(graph.BeginPass("PrepareIndirect", cmd), "BeginPass PrepareIndirect");
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, computeLayout);
            cmd.SetPipeline(preparePSO);
            pool.Bind(cmd.GetNative());
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0, argSet, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1, countSet, nri::BindPoint::COMPUTE);
            ComputeGenConstants gc{};
            gc.RequestedDraws = requestedDraws;
            gc.MaxCap = maxCap;
            gc.ArgCapacity = batch.GetMaxDrawCount();
            gc.StartIndexOffset = 0;
            gc.PatchOffset = patchOffset;
            cmd.SetRootConstants(0, &gc, sizeof(gc), nri::BindPoint::COMPUTE);
            cmd.Dispatch(1, 1, 1);

            // Pass 2: PatchIndirect (must barrier UAV -> UAV!)
            IND_CHECK(graph.BeginPass("PatchIndirect", cmd), "BeginPass PatchIndirect");
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, computeLayout);
            cmd.SetPipeline(patchPSO);
            pool.Bind(cmd.GetNative());
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0, argSet, nri::BindPoint::COMPUTE);
            RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1, countSet, nri::BindPoint::COMPUTE);
            ComputeGenConstants pc{};
            pc.RequestedDraws = 0;
            pc.MaxCap = maxCap;
            pc.ArgCapacity = batch.GetMaxDrawCount();
            pc.StartIndexOffset = 0;
            pc.PatchOffset = patchOffset;
            cmd.SetRootConstants(0, &pc, sizeof(pc), nri::BindPoint::COMPUTE);
            cmd.Dispatch(1, 1, 1);

            // Pass 3: IndirectRender (RenderGraph emits Compute->ArgumentBuffer + IB/VB barriers BEFORE BeginRendering)
            IND_CHECK(graph.BeginPass("IndirectRender", cmd), "BeginPass IndirectRender");
            nri::AttachmentDesc color{};
            color.descriptor = indirectTarget.GetRTV();
            color.clearValue.color.f = { 0.08f, 0.08f, 0.12f, 1.0f };
            color.loadOp = nri::LoadOp::CLEAR;
            color.storeOp = nri::StoreOp::STORE;
            nri::RenderingDesc rd{};
            rd.colors = &color;
            rd.colorNum = 1;
            cmd.BeginRendering(rd);
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, gfxLayout);
            cmd.SetPipeline(gfxPSO);
            cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(kTargetWidth), static_cast<float>(kTargetHeight), 0.0f, 1.0f });
            cmd.SetScissor({ 0, 0, kTargetWidth, kTargetHeight });
            cmd.SetVertexBuffer(0, vb, 0, sizeof(IndirectVertex));
            cmd.SetIndexBuffer(ib, 0, nri::IndexType::UINT32);
            IND_CHECK(batch.RecordDrawIndexed(cmd, slotIndex), "RecordDrawIndexed succeeded inside BeginRendering");
            cmd.EndRendering();
            graph.EndRecording();
            IND_CHECK(graph.IsComplete(), "Indirect graph completed recording");
            return true;
        };

        auto runSingleScenario = [&](RHIIndirectCountMode mode, uint32_t capacity, uint32_t requested, uint32_t expectedRendered, const char* label) -> bool {
            RHIIndirectCommandBatch batch;
            RHIIndirectCommandBatchDesc bDesc;
            bDesc.MaxDrawCount = capacity;
            bDesc.FrameSlotCount = 1;
            bDesc.RequestedMode = mode;
            bDesc.DebugName = label;
            IND_CHECK(batch.Init(bDesc), label);

            RHIDescriptorPool pool;
            RHIDescriptorPoolDesc pDesc;
            pDesc.MaxDescriptorSets = 8;
            pDesc.MaxStorageBuffers = 16;
            pDesc.MaxStructuredBuffers = 16;
            IND_CHECK(pool.Init(pDesc), "Init scenario descriptor pool");
            nri::DescriptorSet* argSet = pool.AllocateDescriptorSet(computeLayout, 0);
            nri::DescriptorSet* countSet = pool.AllocateDescriptorSet(computeLayout, 1);
            IND_CHECK(argSet && countSet, "Allocated scenario descriptor sets");
            IND_CHECK(pool.UpdateBufferRange(argSet, 0, 0, { batch.GetArgumentBuffer(0)->GetUAV() }), "Bound arg UAV");
            IND_CHECK(pool.UpdateBufferRange(countSet, 0, 0, { batch.GetCountBuffer(0)->GetUAV() }), "Bound count UAV");

            RHICommandBuffer cmd;
            IND_CHECK(cmd.Init() && cmd.Begin(), "Scenario cmd begin");
            IND_CHECK(recordIndirectPipeline(cmd, pool, argSet, countSet, batch, 0, requested, capacity, 100u), label);
            IND_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Scenario submit + waitIdle");

            // Verify Compute UAV -> UAV arg & count buffer values via readback
            std::vector<nri::DrawIndexedDesc> readArgs;
            std::vector<uint32_t> readCount;
            IND_CHECK(ReadbackBuffer(*batch.GetArgumentBuffer(0), readArgs), "Readback argument buffer");
            IND_CHECK(ReadbackBuffer(*batch.GetCountBuffer(0), readCount), "Readback count buffer");
            IND_CHECK(readCount.size() >= 1 && readCount[0] == expectedRendered, "Verified clamped DrawIndirect count");
            IND_CHECK(readArgs.size() == capacity, "Verified argument buffer slot count");
            for (uint32_t i = 0; i < capacity; ++i) {
                if (i < expectedRendered) {
                    IND_CHECK(readArgs[i].indexNum == 6u && readArgs[i].instanceNum == 1u &&
                              readArgs[i].baseIndex == i * 6u && readArgs[i].baseVertex == 0 &&
                              readArgs[i].baseInstance == i,
                              "Verified UAV->UAV patched DrawIndexedDesc matches expected");
                } else {
                    IND_CHECK(readArgs[i].instanceNum == 0u, "Verified unused indirect slot has instanceNum == 0");
                }
            }

            std::vector<uint8_t> indirectPx = ReadbackTargetRGBA8(indirectTarget);
            std::vector<uint8_t> directPx;
            IND_CHECK(renderDirectReference(expectedRendered, directPx), "Rendered direct reference");
            IND_CHECK(indirectPx.size() == directPx.size(), "Pixel buffer sizes match");
            size_t diffs = 0;
            for (size_t b = 0; b < indirectPx.size(); ++b) {
                if (indirectPx[b] != directPx[b]) ++diffs;
            }
            std::cout << "  [RHIIndirect] Scenario='" << label << "' mode="
                      << (batch.UsesHardwareCountBuffer() ? "CountBuffer" : "FixedCount")
                      << " rendered=" << expectedRendered << " pixelByteDiffs=" << diffs << "\n";
            IND_CHECK(diffs == 0u, "0 pixel differences vs direct DrawIndexed reference");
            return true;
        };

        // -----------------------------------------------------------------
        // Tests 2..5: Hardware CountBuffer, FixedCount fallback, Zero-draw, Overflow clamp
        // -----------------------------------------------------------------
        if (caps.SupportsDrawIndirectCount) {
            IND_CHECK(runSingleScenario(RHIIndirectCountMode::HardwareCountBuffer, 8, 4, 4, "HardwareCount_4Quads"),
                      "Hardware count-buffer 4 quads parity");
            IND_CHECK(runSingleScenario(RHIIndirectCountMode::HardwareCountBuffer, 4, 0, 0, "HardwareCount_0Draws"),
                      "Hardware count-buffer zero draws");
            IND_CHECK(runSingleScenario(RHIIndirectCountMode::HardwareCountBuffer, 4, 12, 4, "HardwareCount_OverflowClamp"),
                      "Hardware count-buffer overflow clamp");
        } else {
            RHIIndirectCommandBatch unsupportedBatch;
            RHIIndirectCommandBatchDesc ud{};
            ud.MaxDrawCount = 4;
            ud.RequestedMode = RHIIndirectCountMode::HardwareCountBuffer;
            IND_CHECK(!unsupportedBatch.Init(ud), "Explicit HardwareCountBuffer fails cleanly when unsupported");
        }

        IND_CHECK(runSingleScenario(RHIIndirectCountMode::FixedCount, 8, 3, 3, "ForcedFixedCount_3Quads"),
                  "Forced fixed-count 3 quads parity");
        IND_CHECK(runSingleScenario(RHIIndirectCountMode::FixedCount, 4, 0, 0, "ForcedFixedCount_0Draws"),
                  "Forced fixed-count zero draws");
        IND_CHECK(runSingleScenario(RHIIndirectCountMode::FixedCount, 4, 12, 4, "ForcedFixedCount_OverflowClamp"),
                  "Forced fixed-count overflow clamp");

        // -----------------------------------------------------------------
        // Test 6: 3 overlapping frames in flight (no WaitIdle between frames) + deferred retirement
        // -----------------------------------------------------------------
        {
            constexpr uint32_t kSlots = 3;
            RHIIndirectCommandBatch streamBatch;
            RHIIndirectCommandBatchDesc sDesc;
            sDesc.MaxDrawCount = kMaxFixtureQuads;
            sDesc.FrameSlotCount = kSlots;
            sDesc.RequestedMode = RHIIndirectCountMode::Auto;
            sDesc.DebugName = "Streaming3FrameBatch";
            IND_CHECK(streamBatch.Init(sDesc), "Initialized 3-slot overlapping indirect batch");

            RHIDescriptorPool pool;
            RHIDescriptorPoolDesc pDesc;
            pDesc.MaxDescriptorSets = 16;
            pDesc.MaxStorageBuffers = 32;
            pDesc.MaxStructuredBuffers = 32;
            IND_CHECK(pool.Init(pDesc), "Init streaming descriptor pool");

            std::array<nri::DescriptorSet*, kSlots> argSets{};
            std::array<nri::DescriptorSet*, kSlots> countSets{};
            std::array<RHICommandBuffer, kSlots> cmds{};
            std::array<RHICompletionToken, kSlots> tokens{};
            for (uint32_t s = 0; s < kSlots; ++s) {
                argSets[s] = pool.AllocateDescriptorSet(computeLayout, 0);
                countSets[s] = pool.AllocateDescriptorSet(computeLayout, 1);
                IND_CHECK(argSets[s] && countSets[s], "Allocated slot descriptor sets");
                IND_CHECK(pool.UpdateBufferRange(argSets[s], 0, 0, { streamBatch.GetArgumentBuffer(s)->GetUAV() }), "Bound slot arg UAV");
                IND_CHECK(pool.UpdateBufferRange(countSets[s], 0, 0, { streamBatch.GetCountBuffer(s)->GetUAV() }), "Bound slot count UAV");
                IND_CHECK(cmds[s].Init(), "Init slot command buffer");
            }

            const auto queueDrainsBefore = device.GetQueueDrainCount();
            for (uint32_t frame = 0; frame < 6; ++frame) {
                const uint32_t slot = frame % kSlots;
                if (tokens[slot]) {
                    IND_CHECK(device.WaitForCompletion(tokens[slot]), "Waited only for recycled frame slot fence");
                }
                IND_CHECK(cmds[slot].Reset(false) && cmds[slot].Begin(), "Begin slot cmd without full device WaitIdle");
                const uint32_t draws = 1u + (frame % 6u);
                IND_CHECK(recordIndirectPipeline(cmds[slot], pool, argSets[slot], countSets[slot], streamBatch,
                                                 slot, draws, kMaxFixtureQuads, 200u + frame),
                          "Recorded overlapping indirect frame");
                IND_CHECK(cmds[slot].End(), "Ended overlapping frame");

                const nri::CommandBuffer* nativeCmd = cmds[slot].GetNative();
                nri::QueueSubmitDesc submitDesc{};
                submitDesc.commandBuffers = &nativeCmd;
                submitDesc.commandBufferNum = 1;
                IND_CHECK(device.Submit(submitDesc, nullptr, &tokens[slot]), "Submitted overlapping frame with completion token");
            }

            // Destroy a live RHIIndirectCommandBatch immediately after Submit before GPU drain (lease retirement test)
            RHICommandBuffer transientCmd;
            IND_CHECK(transientCmd.Init() && transientCmd.Begin(), "Begin transient lease retirement cmd");
            {
                RHIIndirectCommandBatch ephemeralBatch;
                RHIIndirectCommandBatchDesc eDesc;
                eDesc.MaxDrawCount = 4;
                eDesc.FrameSlotCount = 1;
                eDesc.RequestedMode = RHIIndirectCountMode::Auto;
                eDesc.DebugName = "EphemeralBatch";
                IND_CHECK(ephemeralBatch.Init(eDesc), "Init ephemeral batch");

                nri::DescriptorSet* eArg = pool.AllocateDescriptorSet(computeLayout, 0);
                nri::DescriptorSet* eCnt = pool.AllocateDescriptorSet(computeLayout, 1);
                IND_CHECK(eArg && eCnt &&
                          pool.UpdateBufferRange(eArg, 0, 0, { ephemeralBatch.GetArgumentBuffer(0)->GetUAV() }) &&
                          pool.UpdateBufferRange(eCnt, 0, 0, { ephemeralBatch.GetCountBuffer(0)->GetUAV() }),
                          "Bound ephemeral descriptor sets");
                IND_CHECK(recordIndirectPipeline(transientCmd, pool, eArg, eCnt, ephemeralBatch, 0, 5, 4, 300u),
                          "Recorded ephemeral batch");
                IND_CHECK(transientCmd.End() && transientCmd.Submit(), "Submitted ephemeral batch while live");
                // ephemeralBatch destructs here while GPU work is in flight; RHIResourceLease pins keep buffers alive!
            }
            IND_CHECK(device.WaitIdle(), "Drained overlapping frames + ephemeral batch cleanly");
            IND_CHECK(device.GetQueueDrainCount() == queueDrainsBefore + 1u, "Zero full WaitIdle stalls during 6 overlapping frames");

            // Verify final ephemeral frame matches 4-quad reference (requested 5 clamped to MaxDrawCount 4)
            std::vector<uint8_t> finalPx = ReadbackTargetRGBA8(indirectTarget);
            std::vector<uint8_t> refPx;
            IND_CHECK(renderDirectReference(4, refPx), "Rendered 4-quad reference for final overlapping drain check");
            IND_CHECK(finalPx == refPx, "Overlapping + ephemeral indirect frame rendered identical 4-quad output");
            std::cout << "  [RHIIndirect] Overlapping 3-slot frames + deferred lease retirement PASS\n";
        }

        // -----------------------------------------------------------------
        // Tests 7..9 (M23-A2 / C23-11.2 + C23-18.2): Portable Geometry Indirect ABI,
        // Multi-Bucket Sub-Ranges, Nonzero Offsets, Compute->Indirect/Vertex/SRV Barriers,
        // Indirect-Unavailable Direct Forward Fallback, Overlapping Leases & Submit Faults
        // -----------------------------------------------------------------
        {
            struct GeoPosVertex {
                float X, Y;
            };
            struct GeometryDrawRecord {
                float OffsetX, OffsetY, ScaleX, ScaleY;
                float R, G, B, A;
            };
            struct M23EmitParams {
                uint32_t EnableBucket1 = 1;
                uint32_t Unused0 = 0;
                uint32_t Unused1 = 0;
                uint32_t Unused2 = 0;
            };
            static_assert(sizeof(GeometryDrawRecord) == 32, "GeometryDrawRecord ABI must be 32 bytes");
            static_assert(sizeof(M23EmitParams) == 16, "M23EmitParams ABI must be 16 bytes");

            const char* kM23EmitGeoIndirectHLSL = R"(
struct DrawIndexedCommand {
    uint indexNum;
    uint instanceNum;
    uint baseIndex;
    int baseVertex;
    uint baseInstance;
};

struct GeometryDrawRecord {
    float OffsetX;
    float OffsetY;
    float ScaleX;
    float ScaleY;
    float R;
    float G;
    float B;
    float A;
};

#if defined(__spirv__)
struct M23EmitParams_t {
    uint EnableBucket1;
    uint Unused0;
    uint Unused1;
    uint Unused2;
};
[[vk::push_constant]] M23EmitParams_t M23EmitParams;
#define EnableBucket1 (M23EmitParams.EnableBucket1)
#else
cbuffer M23EmitParams : register(b0, space0) {
    uint EnableBucket1;
    uint Unused0;
    uint Unused1;
    uint Unused2;
};
#endif

RWStructuredBuffer<DrawIndexedCommand> g_Args : register(u0, space8);
RWStructuredBuffer<uint> g_Counts : register(u1, space8);
RWStructuredBuffer<uint> g_InstanceLookup : register(u2, space8);
RWStructuredBuffer<GeometryDrawRecord> g_DrawRecords : register(u3, space8);

void WriteZeroCmd(uint idx) {
    DrawIndexedCommand c;
    c.indexNum = 6u;
    c.instanceNum = 0u;
    c.baseIndex = 0u;
    c.baseVertex = 0;
    c.baseInstance = 0u;
    g_Args[idx] = c;
}

GeometryDrawRecord MakeRec(float ox, float oy, float sx, float sy, float r, float g, float b) {
    GeometryDrawRecord rec;
    rec.OffsetX = ox;
    rec.OffsetY = oy;
    rec.ScaleX = sx;
    rec.ScaleY = sy;
    rec.R = r;
    rec.G = g;
    rec.B = b;
    rec.A = 1.0f;
    return rec;
}

[numthreads(1, 1, 1)]
void M23EmitGeometryIndirectCS(uint3 tid : SV_DispatchThreadID) {
    if (tid.x != 0u) return;

    for (uint i = 0u; i < 8u; ++i) {
        WriteZeroCmd(i);
    }
    for (uint k = 0u; k < 16u; ++k) {
        g_InstanceLookup[k] = 0u;
    }

    // Bucket 0: 2 active indexed draws (indices 0..1, count slot 0)
    g_Counts[0] = 2u;
    {
        DrawIndexedCommand d0;
        d0.indexNum = 6u;
        d0.instanceNum = 2u;
        d0.baseIndex = 6u;
        d0.baseVertex = 4;
        d0.baseInstance = 3u;
        g_Args[0] = d0;

        DrawIndexedCommand d1;
        d1.indexNum = 3u;
        d1.instanceNum = 1u;
        d1.baseIndex = 15u;
        d1.baseVertex = 11;
        d1.baseInstance = 7u;
        g_Args[1] = d1;
    }

    // Bucket 1: 2 active indexed draws (indices 4..5, count slot 1)
    g_Counts[1] = (EnableBucket1 != 0u) ? 2u : 0u;
    if (EnableBucket1 != 0u) {
        DrawIndexedCommand d2;
        d2.indexNum = 6u;
        d2.instanceNum = 2u;
        d2.baseIndex = 21u;
        d2.baseVertex = 14;
        d2.baseInstance = 10u;
        g_Args[4] = d2;

        DrawIndexedCommand d3;
        d3.indexNum = 6u;
        d3.instanceNum = 1u;
        d3.baseIndex = 6u;
        d3.baseVertex = 4;
        d3.baseInstance = 14u;
        g_Args[5] = d3;
    }

    g_InstanceLookup[3]  = 10u;
    g_InstanceLookup[4]  = 11u;
    g_InstanceLookup[7]  = 12u;
    g_InstanceLookup[10] = 13u;
    g_InstanceLookup[11] = 14u;
    g_InstanceLookup[14] = 15u;

    g_DrawRecords[10] = MakeRec(-0.55f,  0.45f, 0.34f, 0.42f, 0.95f, 0.25f, 0.20f);
    g_DrawRecords[11] = MakeRec( 0.00f,  0.45f, 0.34f, 0.42f, 0.20f, 0.90f, 0.30f);
    g_DrawRecords[12] = MakeRec( 0.55f,  0.45f, 0.34f, 0.42f, 0.25f, 0.45f, 0.95f);
    g_DrawRecords[13] = MakeRec(-0.55f, -0.45f, 0.38f, 0.48f, 0.95f, 0.85f, 0.15f);
    g_DrawRecords[14] = MakeRec( 0.00f, -0.45f, 0.38f, 0.48f, 0.90f, 0.25f, 0.90f);
    g_DrawRecords[15] = MakeRec( 0.55f, -0.45f, 0.34f, 0.42f, 0.15f, 0.90f, 0.90f);
}
)";

            const char* kM23GeometryDrawHLSL = R"(
struct GeometryDrawRecord {
    float OffsetX;
    float OffsetY;
    float ScaleX;
    float ScaleY;
    float R;
    float G;
    float B;
    float A;
};

StructuredBuffer<GeometryDrawRecord> g_DrawRecords : register(t0, space8);

struct VSIn {
    float2 LocalPos : POSITION;
    uint DrawRecId  : TEXCOORD0;
};

struct VSOut {
    float4 Position : SV_Position;
    float4 Color    : COLOR0;
};

VSOut M23GeometryVS(VSIn input) {
    GeometryDrawRecord rec = g_DrawRecords[input.DrawRecId];
    VSOut o;
    float2 p = input.LocalPos * float2(rec.ScaleX, rec.ScaleY) + float2(rec.OffsetX, rec.OffsetY);
    o.Position = float4(p, 0.0f, 1.0f);
    o.Color = float4(rec.R, rec.G, rec.B, rec.A);
    return o;
}

float4 M23GeometryPS(VSOut input) : SV_Target0 {
    return input.Color;
}
)";

            RHIShaderBytecode emitGeoCS, m23GeoVS, m23GeoPS;
            IND_CHECK(compile(kM23EmitGeoIndirectHLSL, "M23EmitGeometryIndirectCS", RHIShaderStage::Compute, emitGeoCS),
                      "M23-A2 compiled M23EmitGeometryIndirectCS");
            IND_CHECK(compile(kM23GeometryDrawHLSL, "M23GeometryVS", RHIShaderStage::Vertex, m23GeoVS),
                      "M23-A2 compiled M23GeometryVS");
            IND_CHECK(compile(kM23GeometryDrawHLSL, "M23GeometryPS", RHIShaderStage::Fragment, m23GeoPS),
                      "M23-A2 compiled M23GeometryPS");

            RHIPipelineLayout m23ComputeLayout;
            {
                nri::RootConstantDesc rc{};
                rc.registerIndex = 0;
                rc.size = sizeof(M23EmitParams);
                rc.shaderStages = nri::StageBits::COMPUTE_SHADER;

                nri::DescriptorRangeDesc ranges[4]{};
                for (uint32_t r = 0; r < 4; ++r) {
                    ranges[r].baseRegisterIndex = r;
                    ranges[r].descriptorNum = 1;
                    ranges[r].descriptorType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER;
                    ranges[r].shaderStages = nri::StageBits::COMPUTE_SHADER;
                }
                nri::DescriptorSetDesc space8Set{};
                space8Set.registerSpace = static_cast<uint32_t>(ShaderRegisterSpace::GeometryAndVisibility);
                space8Set.ranges = ranges;
                space8Set.rangeNum = 4;

                nri::PipelineLayoutDesc pl{};
                pl.rootRegisterSpace = static_cast<uint32_t>(ShaderRegisterSpace::PerDrawAndView);
                pl.rootConstants = &rc;
                pl.rootConstantNum = 1;
                pl.descriptorSets = &space8Set;
                pl.descriptorSetNum = 1;
                pl.shaderStages = nri::StageBits::COMPUTE_SHADER;
                IND_CHECK(m23ComputeLayout.Init(pl), "M23-A2 initialized space0+space8 compute layout");
            }

            RHIPipelineLayout m23GfxLayout;
            {
                nri::DescriptorRangeDesc range{};
                range.baseRegisterIndex = 0;
                range.descriptorNum = 1;
                range.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
                range.shaderStages = nri::StageBits::VERTEX_SHADER;

                nri::DescriptorSetDesc space8Set{};
                space8Set.registerSpace = static_cast<uint32_t>(ShaderRegisterSpace::GeometryAndVisibility);
                space8Set.ranges = &range;
                space8Set.rangeNum = 1;

                nri::PipelineLayoutDesc pl{};
                pl.descriptorSets = &space8Set;
                pl.descriptorSetNum = 1;
                pl.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
                IND_CHECK(m23GfxLayout.Init(pl), "M23-A2 initialized space8 graphics layout");
            }

            nri::Pipeline* emitGeoPSO = RHIPipelineCache::Get().GetOrCreateComputePipeline({ &m23ComputeLayout, emitGeoCS });
            nri::Pipeline* m23GeoPSO = nullptr;
            {
                RHIGraphicsPipelineDesc gd;
                gd.Layout = &m23GfxLayout;
                gd.Shaders = { m23GeoVS, m23GeoPS };
                gd.Rasterizer.CullMode = nri::CullMode::NONE;
                gd.DepthStencil.DepthTestEnable = false;
                gd.DepthStencil.DepthWriteEnable = false;
                gd.DepthStencil.DepthStencilFormat = nri::Format::UNKNOWN;
                gd.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
                gd.ColorAttachmentFormats = { nri::Format::RGBA8_UNORM };
                gd.VertexInput.Streams = {
                    { 0, static_cast<uint16_t>(sizeof(GeoPosVertex)), nri::VertexStreamStepRate::PER_VERTEX },
                    { 1, static_cast<uint16_t>(sizeof(uint32_t)), nri::VertexStreamStepRate::PER_INSTANCE }
                };
                gd.VertexInput.Attributes = {
                    { "POSITION", 0, 0, 0, nri::Format::RG32_SFLOAT, 0 },
                    { "TEXCOORD", 0, 1, 0, nri::Format::R32_UINT, 1 }
                };
                m23GeoPSO = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gd);
            }
            IND_CHECK(emitGeoPSO != nullptr && m23GeoPSO != nullptr, "M23-A2 created compute & graphics geometry pipelines");

            // Shared multi-shape vertex & index buffers with sentinel padding before valid shapes
            const std::vector<GeoPosVertex> geoVertices = {
                // [0..3]: offscreen sentinels
                { 99.0f, 99.0f }, { 99.0f, 99.0f }, { 99.0f, 99.0f }, { 99.0f, 99.0f },
                // [4..7]: Unit quad (baseVertex = 4)
                { -0.5f, -0.5f }, {  0.5f, -0.5f }, {  0.5f,  0.5f }, { -0.5f,  0.5f },
                // [8..10]: sentinels
                { 99.0f, 99.0f }, { 99.0f, 99.0f }, { 99.0f, 99.0f },
                // [11..13]: Right triangle (baseVertex = 11)
                { -0.5f, -0.5f }, {  0.5f, -0.5f }, { -0.5f,  0.5f },
                // [14..17]: Diamond (baseVertex = 14)
                {  0.0f, -0.5f }, {  0.5f,  0.0f }, {  0.0f,  0.5f }, { -0.5f,  0.0f }
            };
            const std::vector<uint32_t> geoIndices = {
                // [0..5]: sentinel indices
                0u, 1u, 2u, 0u, 2u, 3u,
                // [6..11]: Quad (baseIndex = 6)
                0u, 1u, 2u, 0u, 2u, 3u,
                // [12..14]: sentinels
                0u, 1u, 2u,
                // [15..17]: Triangle (baseIndex = 15)
                0u, 1u, 2u,
                // [18..20]: sentinels
                0u, 1u, 2u,
                // [21..26]: Diamond (baseIndex = 21)
                0u, 1u, 2u, 0u, 2u, 3u
            };
            RHIBuffer geoVB, geoIB;
            IND_CHECK(geoVB.Init(RHIBufferDesc::Vertex(geoVertices.size() * sizeof(GeoPosVertex), RHIMemoryLocation::Device, "M23_GeoVB"), geoVertices.data()) &&
                      geoIB.Init(RHIBufferDesc::Index(geoIndices.size() * sizeof(uint32_t), RHIMemoryLocation::Device, "M23_GeoIB"), geoIndices.data()),
                      "M23-A2 initialized shared multi-shape VB/IB with nonzero offsets");

            const auto activePolicy = RenderBackendPolicy::FromDevice(caps);
            RHIBuffer drawRecordsBuf;
            IND_CHECK(drawRecordsBuf.Init(RHIBufferDesc::Structured(32, sizeof(GeometryDrawRecord), true, RHIMemoryLocation::Device, "M23_DrawRecords")),
                      "M23-A2 initialized DrawRecords StructuredBuffer");

            auto bindComputeSpace8 = [](RHIDescriptorPool& pool, nri::DescriptorSet* set,
                                        RHIIndirectCommandBatch& batch, uint32_t slot, RHIBuffer& records) -> bool {
                return set &&
                       pool.UpdateBufferRange(set, 0, 0, { batch.GetArgumentBuffer(slot)->GetUAV() }) &&
                       pool.UpdateBufferRange(set, 1, 0, { batch.GetCountBuffer(slot)->GetUAV() }) &&
                       pool.UpdateBufferRange(set, 2, 0, { batch.GetInstanceLookupBuffer(slot)->GetUAV() }) &&
                       pool.UpdateBufferRange(set, 3, 0, { records.GetUAV() });
            };

            auto recordM23GeometryGraph = [&](RHICommandBuffer& cmd,
                                              RHIDescriptorPool& pool,
                                              nri::DescriptorSet* compSet,
                                              nri::DescriptorSet* gfxSet,
                                              RHIIndirectCommandBatch& batch,
                                              uint32_t slot,
                                              RHIBuffer& records,
                                              uint32_t enableBucket1) -> bool {
                RenderGraph graph;
                graph.SetBackendPolicy(&activePolicy);
                const auto rtId = graph.Import("IndirectRT", indirectTarget.GetNative(), false);
                auto argLease = batch.AcquireArgumentLease(slot);
                auto countLease = batch.AcquireCountLease(slot);
                auto lookupLease = batch.AcquireInstanceLookupLease(slot);
                auto recLease = records.AcquireLease();

                graph.AddPass("M23EmitGeometryIndirect", {});
                IND_CHECK(graph.RequirePassFeatures("M23EmitGeometryIndirect",
                              M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::ClusterCutAndPhase1Cull)),
                          "M23-A2 compute pass feature check");
                std::string contractErr;
                IND_CHECK(M23GraphContract::DeclareBufferRole(graph, "M23EmitGeometryIndirect",
                              M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                              argLease, RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false, &contractErr) &&
                          M23GraphContract::DeclareBufferRole(graph, "M23EmitGeometryIndirect",
                              M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                              countLease, RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false, &contractErr) &&
                          graph.DeclareBuffer("M23EmitGeometryIndirect", lookupLease, RHIAccess::ShaderResourceStorage,
                              RenderGraph::Access::Write, false, "M23_InstanceLookup") &&
                          graph.DeclareBuffer("M23EmitGeometryIndirect", recLease, RHIAccess::ShaderResourceStorage,
                              RenderGraph::Access::Write, false, "M23_DrawRecords"),
                          "M23-A2 compute pass resource declarations");

                graph.AddPass("M23GeometryIndirectDraw", {
                    { rtId, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
                }, {"M23EmitGeometryIndirect"});
                IND_CHECK(graph.DeclareBuffer("M23GeometryIndirectDraw", geoVB.AcquireLease(), RHIAccess::VertexBuffer,
                              RenderGraph::Access::Read, true, "M23_GeoVB") &&
                          graph.DeclareBuffer("M23GeometryIndirectDraw", geoIB.AcquireLease(), RHIAccess::IndexBuffer,
                              RenderGraph::Access::Read, true, "M23_GeoIB") &&
                          M23GraphContract::DeclareBufferRole(graph, "M23GeometryIndirectDraw",
                              M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                              argLease, RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, false, &contractErr) &&
                          graph.DeclareBuffer("M23GeometryIndirectDraw", lookupLease, RHIAccess::VertexBuffer,
                              RenderGraph::Access::Read, false, "M23_InstanceLookup") &&
                          graph.DeclareBuffer("M23GeometryIndirectDraw", recLease, RHIAccess::ShaderResourceRead,
                              RenderGraph::Access::Read, false, "M23_DrawRecords"),
                          "M23-A2 graphics pass buffer declarations");
                if (batch.UsesHardwareCountBuffer()) {
                    IND_CHECK(M23GraphContract::DeclareBufferRole(graph, "M23GeometryIndirectDraw",
                                  M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                  countLease, RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, false, &contractErr),
                              "M23-A2 graphics pass count declaration");
                }

                IND_CHECK(graph.Compile(true), ("M23-A2 geometry graph compile failed: " + graph.GetError()).c_str());

                IND_CHECK(graph.BeginPass("M23EmitGeometryIndirect", cmd), "M23-A2 BeginPass compute");
                cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m23ComputeLayout);
                cmd.SetPipeline(emitGeoPSO);
                pool.Bind(cmd.GetNative());
                RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0, compSet, nri::BindPoint::COMPUTE);
                M23EmitParams params{};
                params.EnableBucket1 = enableBucket1;
                cmd.SetRootConstants(0, &params, sizeof(params), nri::BindPoint::COMPUTE);
                cmd.Dispatch(1, 1, 1);

                IND_CHECK(graph.BeginPass("M23GeometryIndirectDraw", cmd), "M23-A2 BeginPass graphics");
                nri::AttachmentDesc color{};
                color.descriptor = indirectTarget.GetRTV();
                color.clearValue.color.f = { 0.05f, 0.06f, 0.09f, 1.0f };
                color.loadOp = nri::LoadOp::CLEAR;
                color.storeOp = nri::StoreOp::STORE;
                nri::RenderingDesc rd{};
                rd.colors = &color;
                rd.colorNum = 1;
                cmd.BeginRendering(rd);
                cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m23GfxLayout);
                cmd.SetPipeline(m23GeoPSO);
                pool.Bind(cmd.GetNative());
                RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0, gfxSet, nri::BindPoint::GRAPHICS);
                cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(kTargetWidth), static_cast<float>(kTargetHeight), 0.0f, 1.0f });
                cmd.SetScissor({ 0, 0, kTargetWidth, kTargetHeight });
                cmd.SetVertexBuffer(0, geoVB, 0, sizeof(GeoPosVertex));
                cmd.SetVertexBuffer(1, *batch.GetInstanceLookupBuffer(slot), 0, sizeof(uint32_t));
                cmd.SetIndexBuffer(geoIB, 0, nri::IndexType::UINT32);
                const uint64_t bucket1ArgOffset = 4ull * kIndirectDrawIndexedCommandSize;
                IND_CHECK(batch.RecordDrawIndexed(cmd, slot, 4u, 0ull, 0ull), "M23-A2 indirect bucket 0 draw");
                IND_CHECK(batch.RecordDrawIndexed(cmd, slot, 4u, bucket1ArgOffset, kIndirectCountStrideBytes),
                          "M23-A2 indirect bucket 1 draw");
                cmd.EndRendering();
                graph.EndRecording();
                return graph.IsComplete();
            };

            auto renderM23DirectReference = [&](RHIBuffer& lookupBuf, RHIBuffer& records,
                                                RHIDescriptorPool& pool, nri::DescriptorSet* gfxSet,
                                                bool includeBucket1, std::vector<uint8_t>& outPx) -> bool {
                RHICommandBuffer cmd;
                IND_CHECK(cmd.Init() && cmd.Begin(), "M23-A2 direct ref cmd begin");
                {
                    RenderGraph graph;
                    const auto rtId = graph.Import("DirectRT", directTarget.GetNative(), false);
                    graph.AddPass("M23DirectRef", {
                        { rtId, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
                    });
                    IND_CHECK(graph.DeclareBuffer("M23DirectRef", geoVB.AcquireLease(), RHIAccess::VertexBuffer) &&
                              graph.DeclareBuffer("M23DirectRef", geoIB.AcquireLease(), RHIAccess::IndexBuffer) &&
                              graph.DeclareBuffer("M23DirectRef", lookupBuf.AcquireLease(), RHIAccess::VertexBuffer) &&
                              graph.DeclareBuffer("M23DirectRef", records.AcquireLease(), RHIAccess::ShaderResourceRead),
                              "M23-A2 direct ref declarations");
                    IND_CHECK(graph.Compile(true) && graph.BeginPass("M23DirectRef", cmd), "M23-A2 direct ref begin");

                    nri::AttachmentDesc color{};
                    color.descriptor = directTarget.GetRTV();
                    color.clearValue.color.f = { 0.05f, 0.06f, 0.09f, 1.0f };
                    color.loadOp = nri::LoadOp::CLEAR;
                    color.storeOp = nri::StoreOp::STORE;
                    nri::RenderingDesc rd{};
                    rd.colors = &color;
                    rd.colorNum = 1;
                    cmd.BeginRendering(rd);
                    cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, m23GfxLayout);
                    cmd.SetPipeline(m23GeoPSO);
                    pool.Bind(cmd.GetNative());
                    RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0, gfxSet, nri::BindPoint::GRAPHICS);
                    cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(kTargetWidth), static_cast<float>(kTargetHeight), 0.0f, 1.0f });
                    cmd.SetScissor({ 0, 0, kTargetWidth, kTargetHeight });
                    cmd.SetVertexBuffer(0, geoVB, 0, sizeof(GeoPosVertex));
                    cmd.SetVertexBuffer(1, lookupBuf, 0, sizeof(uint32_t));
                    cmd.SetIndexBuffer(geoIB, 0, nri::IndexType::UINT32);
                    cmd.DrawIndexed(6u, 2u, 6u, 4, 3u);
                    cmd.DrawIndexed(3u, 1u, 15u, 11, 7u);
                    if (includeBucket1) {
                        cmd.DrawIndexed(6u, 2u, 21u, 14, 10u);
                        cmd.DrawIndexed(6u, 1u, 6u, 4, 14u);
                    }
                    cmd.EndRendering();
                    graph.EndRecording();
                }
                IND_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "M23-A2 direct ref submit");
                outPx = ReadbackTargetRGBA8(directTarget);
                IND_CHECK(outPx.size() == kTargetWidth * kTargetHeight * 4u, "M23-A2 direct ref readback");
                return true;
            };

            // Test 7: Run HardwareCountBuffer (when supported) and FixedCount across nonzero offsets & 2 buckets
            std::vector<uint8_t> m23RefAllPixels;
            {
                std::vector<RHIIndirectCountMode> modes;
                if (caps.SupportsDrawIndirectCount) {
                    modes.push_back(RHIIndirectCountMode::HardwareCountBuffer);
                }
                modes.push_back(RHIIndirectCountMode::FixedCount);

                for (RHIIndirectCountMode mode : modes) {
                    RHIIndirectCommandBatch batch;
                    RHIIndirectCommandBatchDesc bd;
                    bd.MaxDrawCount = 8;
                    bd.FrameSlotCount = 1;
                    bd.RequestedMode = mode;
                    bd.CountCapacity = 2;
                    bd.EnableInstanceLookup = true;
                    bd.MaxInstanceLookupCount = 16;
                    bd.DebugName = "M23A2_GeometryBatch";
                    IND_CHECK(batch.Init(bd) && batch.GetCountCapacity() == 2 && batch.HasInstanceLookupBuffer(),
                              "M23-A2 initialized multi-bucket geometry indirect batch");

                    RHIDescriptorPool pool;
                    RHIDescriptorPoolDesc pd;
                    pd.MaxDescriptorSets = 8;
                    pd.MaxStructuredBuffers = 16;
                    pd.MaxStorageStructuredBuffers = 16;
                    IND_CHECK(pool.Init(pd), "M23-A2 geometry pool init");

                    nri::DescriptorSet* compSet = pool.AllocateDescriptorSet(m23ComputeLayout, 0);
                    nri::DescriptorSet* gfxSet = pool.AllocateDescriptorSet(m23GfxLayout, 0);
                    IND_CHECK(bindComputeSpace8(pool, compSet, batch, 0, drawRecordsBuf) &&
                              gfxSet && pool.UpdateBufferRange(gfxSet, 0, 0, { drawRecordsBuf.GetSRV() }),
                              "M23-A2 bound compute & graphics space8 descriptor sets");

                    RHICommandBuffer cmd;
                    IND_CHECK(cmd.Init() && cmd.Begin(), "M23-A2 Test 7 cmd begin");
                    IND_CHECK(recordM23GeometryGraph(cmd, pool, compSet, gfxSet, batch, 0, drawRecordsBuf, 1u),
                              "M23-A2 Test 7 recorded compute->indirect/vertex/srv graph");
                    IND_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "M23-A2 Test 7 submit + waitIdle");

                    std::vector<uint8_t> indPx = ReadbackTargetRGBA8(indirectTarget);
                    std::vector<uint8_t> refPx;
                    IND_CHECK(renderM23DirectReference(*batch.GetInstanceLookupBuffer(0), drawRecordsBuf, pool, gfxSet, true, refPx),
                              "M23-A2 Test 7 direct reference");
                    size_t nonClear = 0, diffs = 0;
                    for (size_t i = 0; i < indPx.size(); i += 4u) {
                        if (indPx[i] != 13 || indPx[i + 1] != 15 || indPx[i + 2] != 23) ++nonClear;
                    }
                    for (size_t b = 0; b < indPx.size(); ++b) {
                        if (indPx[b] != refPx[b]) ++diffs;
                    }
                    std::cout << "  [M23-A2] GeometryIndirect mode="
                              << (batch.UsesHardwareCountBuffer() ? "HardwareCountBuffer" : "FixedCount")
                              << " nonClearPixels=" << nonClear << " pixelByteDiffs=" << diffs << "\n";
                    IND_CHECK(nonClear > 1000u && diffs == 0u,
                              "M23-A2 Test 7 geometry indirect matches direct reference with nonzero coverage");
                    if (m23RefAllPixels.empty()) {
                        m23RefAllPixels = std::move(refPx);
                    }
                }
            }

            // Test 8: Invalid range contract checks & Indirect-unavailable direct Forward fallback (C23-11.2)
            {
                RHIIndirectCommandBatch rangeBatch;
                RHIIndirectCommandBatchDesc bd;
                bd.MaxDrawCount = 8;
                bd.FrameSlotCount = 2;
                bd.RequestedMode = RHIIndirectCountMode::Auto;
                bd.CountCapacity = 2;
                bd.EnableInstanceLookup = true;
                bd.MaxInstanceLookupCount = 16;
                bd.DebugName = "M23A2_RangeCheckBatch";
                IND_CHECK(rangeBatch.Init(bd), "M23-A2 Test 8 range batch init");

                IND_CHECK(rangeBatch.IsRangeValid(0, 4, 0, 0) &&
                          rangeBatch.IsRangeValid(1, 4, 4ull * kIndirectDrawIndexedCommandSize, kIndirectCountStrideBytes) &&
                          !rangeBatch.IsRangeValid(2, 1, 0, 0) &&
                          !rangeBatch.IsRangeValid(0, 9, 0, 0) &&
                          !rangeBatch.IsRangeValid(0, 1, 2, 0) &&
                          !rangeBatch.IsRangeValid(0, 3, 6ull * kIndirectDrawIndexedCommandSize, 0) &&
                          !rangeBatch.IsRangeValid(0, 1, 0, 2) &&
                          !rangeBatch.IsRangeValid(0, 1, 0, 8),
                          "M23-A2 Test 8 IsRangeValid catches OOB slot, drawCapOverride, argOffset, and countOffset");

                // Runtime RecordDrawIndexed rejection + RecordDrawIndexedIndirect maxDrawNum==0 malformed range checks
                RHICommandBuffer cmd;
                IND_CHECK(cmd.Init() && cmd.Begin(), "M23-A2 Test 8 cmd begin");
                RenderGraph graph;
                graph.AddPass("RangeReject", {});
                IND_CHECK(graph.DeclareBuffer("RangeReject", rangeBatch.AcquireArgumentLease(0), RHIAccess::ArgumentBuffer),
                          "M23-A2 Test 8 declare arg buffer");
                if (rangeBatch.UsesHardwareCountBuffer()) {
                    IND_CHECK(graph.DeclareBuffer("RangeReject", rangeBatch.AcquireCountLease(0), RHIAccess::ArgumentBuffer),
                              "M23-A2 Test 8 declare count buffer");
                }
                IND_CHECK(graph.Compile(true) && graph.BeginPass("RangeReject", cmd), "M23-A2 Test 8 begin pass");
                IND_CHECK(!rangeBatch.RecordDrawIndexed(cmd, 0, 9, 0, 0) &&
                          !rangeBatch.RecordDrawIndexed(cmd, 0, 3, 6ull * kIndirectDrawIndexedCommandSize, 0) &&
                          !cmd.RecordDrawIndexedIndirect(*rangeBatch.GetArgumentBuffer(0), 2, 0, kIndirectDrawIndexedCommandSize, nullptr, 0) &&
                          !cmd.RecordDrawIndexedIndirect(*rangeBatch.GetArgumentBuffer(0), 0, 0, 16, nullptr, 0),
                          "M23-A2 Test 8 RecordDrawIndexed & maxDrawNum==0 reject invalid ranges while keeping stream alive");
                graph.EndRecording();
                IND_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "M23-A2 Test 8 empty valid pass submits cleanly");

                // Direct Forward fallback verification when device lacks GPU indirect support
                RHIDeviceCapabilities noIndirectCaps = caps;
                noIndirectCaps.SupportsComputeShaders = false;
                noIndirectCaps.SupportsDrawIndirectCount = false;
                noIndirectCaps.MaxDrawIndirectCount = 0;
                const auto noIndirectPolicy = RenderBackendPolicy::FromDevice(noIndirectCaps);
                SceneRenderSettings authored;
                authored.GeometryRouteMode = GeometryVisibilityMode::GPUIndirectLOD;
                ViewRoutePolicyInput routeInput{};
                routeInput.ViewKind = RenderViewKind::Main;
                routeInput.HasDepth = true;
                const auto resolved = ResolveEffectiveViewRoute(noIndirectPolicy, authored, routeInput);
                IND_CHECK(authored.GeometryRouteMode == GeometryVisibilityMode::GPUIndirectLOD &&
                          resolved.GeometryRoute == EffectiveGeometryRoute::CPUForward &&
                          resolved.IndirectCountMode == EffectiveIndirectCountMode::None,
                          "M23-A2 Test 8 indirect-unavailable policy selects CPUForward direct draw without mutating authored settings");

                // Execute direct Forward fallback drawing the exact same geometry via InstanceLookup + DrawRecords SRV
                RHIDescriptorPool pool;
                RHIDescriptorPoolDesc pd;
                pd.MaxDescriptorSets = 8;
                pd.MaxStructuredBuffers = 16;
                pd.MaxStorageStructuredBuffers = 16;
                IND_CHECK(pool.Init(pd), "M23-A2 Test 8 direct fallback pool init");
                nri::DescriptorSet* compSet = pool.AllocateDescriptorSet(m23ComputeLayout, 0);
                nri::DescriptorSet* gfxSet = pool.AllocateDescriptorSet(m23GfxLayout, 0);
                IND_CHECK(bindComputeSpace8(pool, compSet, rangeBatch, 0, drawRecordsBuf) &&
                          gfxSet && pool.UpdateBufferRange(gfxSet, 0, 0, { drawRecordsBuf.GetSRV() }),
                          "M23-A2 Test 8 bound fallback descriptor sets");

                // Populate lookup/drawRecords via compute then render using direct Forward reference
                RHICommandBuffer prepCmd;
                IND_CHECK(prepCmd.Init() && prepCmd.Begin(), "M23-A2 Test 8 prep cmd begin");
                IND_CHECK(recordM23GeometryGraph(prepCmd, pool, compSet, gfxSet, rangeBatch, 0, drawRecordsBuf, 1u) &&
                          prepCmd.End() && prepCmd.Submit() && device.WaitIdle(),
                          "M23-A2 Test 8 populated fallback geometry tables");

                std::vector<uint8_t> fallbackPx;
                IND_CHECK(renderM23DirectReference(*rangeBatch.GetInstanceLookupBuffer(0), drawRecordsBuf, pool, gfxSet, true, fallbackPx) &&
                          fallbackPx == m23RefAllPixels,
                          "M23-A2 Test 8 indirect-unavailable direct DrawIndexed Forward fallback reproduces exact image");
            }

            // Test 9: Overlapping Leases, Recording Failure Recovery & Submission Failure Rejection (C23-18.2)
            {
                // 9a: Recording failure inside M23 graph (missing DrawRecords SRV declaration) -> clean Reset(false) recovery
                {
                    RHIIndirectCommandBatch recBatch;
                    RHIIndirectCommandBatchDesc bd;
                    bd.MaxDrawCount = 8;
                    bd.FrameSlotCount = 1;
                    bd.CountCapacity = 2;
                    bd.EnableInstanceLookup = true;
                    bd.MaxInstanceLookupCount = 16;
                    IND_CHECK(recBatch.Init(bd), "M23-A2 9a batch init");

                    RHIDescriptorPool pool;
                    RHIDescriptorPoolDesc pd;
                    pd.MaxDescriptorSets = 8;
                    pd.MaxStructuredBuffers = 8;
                    pd.MaxStorageStructuredBuffers = 8;
                    IND_CHECK(pool.Init(pd), "M23-A2 9a pool init");
                    nri::DescriptorSet* gfxSet = pool.AllocateDescriptorSet(m23GfxLayout, 0);
                    IND_CHECK(gfxSet && pool.UpdateBufferRange(gfxSet, 0, 0, { drawRecordsBuf.GetSRV() }),
                              "M23-A2 9a bound gfxSet");

                    RHICommandBuffer cmd;
                    IND_CHECK(cmd.Init() && cmd.Begin(), "M23-A2 9a recording begins");
                    {
                        RenderGraph failGraph;
                        failGraph.AddPass("UndeclaredSrvPass", {});
                        IND_CHECK(failGraph.Compile(true) && failGraph.BeginPass("UndeclaredSrvPass", cmd),
                                  "M23-A2 9a begin partial pass");
                        RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0, gfxSet, nri::BindPoint::GRAPHICS);
                        IND_CHECK(!cmd.IsRecording() && !cmd.IsExecutable() && !failGraph.GetError().empty() &&
                                  !cmd.End() && !cmd.Submit() && !cmd.Begin(),
                                  "M23-A2 9a undeclared SRV descriptor aborts recording & blocks End/Submit/Begin");
                    }
                    IND_CHECK(cmd.Reset(false) && cmd.Begin() && cmd.End() && cmd.Submit() && device.WaitIdle(),
                              "M23-A2 9a Reset(false) recovers cleanly after recording failure");
                }

                // 9b: 3-slot overlapping M23 geometry indirect + ephemeral batch/buffer destruction before drain
                {
                    constexpr uint32_t kSlots = 3;
                    RHIIndirectCommandBatch streamBatch;
                    RHIIndirectCommandBatchDesc sd;
                    sd.MaxDrawCount = 8;
                    sd.FrameSlotCount = kSlots;
                    sd.RequestedMode = RHIIndirectCountMode::Auto;
                    sd.CountCapacity = 2;
                    sd.EnableInstanceLookup = true;
                    sd.MaxInstanceLookupCount = 16;
                    sd.DebugName = "M23A2_StreamBatch";
                    IND_CHECK(streamBatch.Init(sd), "M23-A2 9b initialized 3-slot stream batch");

                    RHIDescriptorPool pool;
                    RHIDescriptorPoolDesc pd;
                    pd.MaxDescriptorSets = 16;
                    pd.MaxStructuredBuffers = 32;
                    pd.MaxStorageStructuredBuffers = 32;
                    IND_CHECK(pool.Init(pd), "M23-A2 9b stream pool init");

                    std::array<nri::DescriptorSet*, kSlots> compSets{};
                    std::array<nri::DescriptorSet*, kSlots> gfxSets{};
                    std::array<RHICommandBuffer, kSlots> cmds{};
                    std::array<RHICompletionToken, kSlots> tokens{};
                    for (uint32_t s = 0; s < kSlots; ++s) {
                        compSets[s] = pool.AllocateDescriptorSet(m23ComputeLayout, 0);
                        gfxSets[s] = pool.AllocateDescriptorSet(m23GfxLayout, 0);
                        IND_CHECK(bindComputeSpace8(pool, compSets[s], streamBatch, s, drawRecordsBuf) &&
                                  gfxSets[s] && pool.UpdateBufferRange(gfxSets[s], 0, 0, { drawRecordsBuf.GetSRV() }),
                                  "M23-A2 9b bound stream slot descriptors");
                        IND_CHECK(cmds[s].Init(), "M23-A2 9b init slot cmd");
                    }

                    const auto drainsBefore = device.GetQueueDrainCount();
                    for (uint32_t frame = 0; frame < 6; ++frame) {
                        const uint32_t slot = frame % kSlots;
                        if (tokens[slot]) {
                            IND_CHECK(device.WaitForCompletion(tokens[slot]), "M23-A2 9b wait recycled slot fence");
                        }
                        IND_CHECK(cmds[slot].Reset(false) && cmds[slot].Begin(), "M23-A2 9b begin overlapping frame");
                        IND_CHECK(recordM23GeometryGraph(cmds[slot], pool, compSets[slot], gfxSets[slot],
                                                         streamBatch, slot, drawRecordsBuf, (frame % 2u) == 0u ? 1u : 0u) &&
                                  cmds[slot].End(),
                                  "M23-A2 9b recorded overlapping geometry frame");

                        const nri::CommandBuffer* nativeCmd = cmds[slot].GetNative();
                        nri::QueueSubmitDesc submitDesc{};
                        submitDesc.commandBuffers = &nativeCmd;
                        submitDesc.commandBufferNum = 1;
                        IND_CHECK(device.Submit(submitDesc, nullptr, &tokens[slot]),
                                  "M23-A2 9b submitted overlapping frame");
                        IND_CHECK(!cmds[slot].Submit(),
                                  "M23-A2 9b rejects unsafe duplicate Submit on already-submitted cmd");
                    }

                    // Submit ephemeral batch + ephemeral StructuredBuffer and destroy wrappers before drain
                    {
                        RHIIndirectCommandBatch ephBatch;
                        RHIIndirectCommandBatchDesc ed;
                        ed.MaxDrawCount = 8;
                        ed.FrameSlotCount = 1;
                        ed.CountCapacity = 2;
                        ed.EnableInstanceLookup = true;
                        ed.MaxInstanceLookupCount = 16;
                        ed.DebugName = "M23A2_Ephemeral";
                        IND_CHECK(ephBatch.Init(ed), "M23-A2 9b ephemeral batch init");

                        RHIBuffer ephRecords;
                        IND_CHECK(ephRecords.Init(RHIBufferDesc::Structured(32, sizeof(GeometryDrawRecord), true,
                                                                          RHIMemoryLocation::Device, "M23A2_EphRecords")),
                                  "M23-A2 9b ephemeral drawRecords init");

                        nri::DescriptorSet* eComp = pool.AllocateDescriptorSet(m23ComputeLayout, 0);
                        nri::DescriptorSet* eGfx = pool.AllocateDescriptorSet(m23GfxLayout, 0);
                        IND_CHECK(bindComputeSpace8(pool, eComp, ephBatch, 0, ephRecords) &&
                                  eGfx && pool.UpdateBufferRange(eGfx, 0, 0, { ephRecords.GetSRV() }),
                                  "M23-A2 9b bound ephemeral descriptor sets");

                        RHICommandBuffer eCmd;
                        IND_CHECK(eCmd.Init() && eCmd.Begin() &&
                                  recordM23GeometryGraph(eCmd, pool, eComp, eGfx, ephBatch, 0, ephRecords, 1u) &&
                                  eCmd.End() && eCmd.Submit(),
                                  "M23-A2 9b submitted ephemeral geometry batch while live");
                    }

                    IND_CHECK(device.WaitIdle() && device.GetQueueDrainCount() == drainsBefore + 1u,
                              "M23-A2 9b drained overlapping + ephemeral frames with zero mid-loop WaitIdle stalls");
                    const std::vector<uint8_t> finalPx = ReadbackTargetRGBA8(indirectTarget);
                    IND_CHECK(finalPx == m23RefAllPixels,
                              "M23-A2 9b ephemeral overlapping frame output matches reference pixel-for-pixel");
                }

                // 9c: Submission failure rejection + transitive lease retention + post-failure reuse refusal
                // NOTE: Leaves device in RHIDeviceState::Stopping before WaitIdle() & Shutdown().
                {
                    RHIIndirectCommandBatch failBatch;
                    RHIIndirectCommandBatchDesc bd;
                    bd.MaxDrawCount = 8;
                    bd.FrameSlotCount = 1;
                    bd.CountCapacity = 2;
                    bd.EnableInstanceLookup = true;
                    bd.MaxInstanceLookupCount = 16;
                    bd.DebugName = "M23A2_SubmitFailBatch";
                    IND_CHECK(failBatch.Init(bd), "M23-A2 9c batch init");

                    RHIDescriptorPool pool;
                    RHIDescriptorPoolDesc pd;
                    pd.MaxDescriptorSets = 8;
                    pd.MaxStructuredBuffers = 16;
                    pd.MaxStorageStructuredBuffers = 16;
                    IND_CHECK(pool.Init(pd), "M23-A2 9c pool init");

                    nri::DescriptorSet* compSet = pool.AllocateDescriptorSet(m23ComputeLayout, 0);
                    nri::DescriptorSet* gfxSet = pool.AllocateDescriptorSet(m23GfxLayout, 0);
                    IND_CHECK(bindComputeSpace8(pool, compSet, failBatch, 0, drawRecordsBuf) &&
                              gfxSet && pool.UpdateBufferRange(gfxSet, 0, 0, { drawRecordsBuf.GetSRV() }),
                              "M23-A2 9c bound descriptor sets");

                    const RHIResourceLease argLease = failBatch.AcquireArgumentLease(0);
                    const RHIResourceLease countLease = failBatch.AcquireCountLease(0);
                    const RHIResourceLease lookupLease = failBatch.AcquireInstanceLookupLease(0);
                    const RHIResourceLease recLease = drawRecordsBuf.AcquireLease();
                    const RHIResourceLease compSetLease = device.GetResources().AcquireNative(compSet);
                    const RHIResourceLease gfxSetLease = device.GetResources().AcquireNative(gfxSet);

                    RHICommandBuffer cmd;
                    IND_CHECK(cmd.Init() && cmd.Begin() &&
                              recordM23GeometryGraph(cmd, pool, compSet, gfxSet, failBatch, 0, drawRecordsBuf, 1u) &&
                              cmd.End() && cmd.IsExecutable(),
                              "M23-A2 9c recorded executable geometry indirect command buffer");
                    const RHIResourceLease cmdLease = cmd.AcquireLease();

                    bool submitFaultTriggered = false;
                    {
                        ScopedRHIFault fault([&](std::string_view op) -> std::optional<nri::Result> {
                            if (op == "QueueSubmit" && !submitFaultTriggered) {
                                submitFaultTriggered = true;
                                return nri::Result::FAILURE;
                            }
                            return {};
                        });
                        const nri::CommandBuffer* nativeCmd = cmd.GetNative();
                        nri::QueueSubmitDesc sd{};
                        sd.commandBuffers = &nativeCmd;
                        sd.commandBufferNum = 1;
                        RHICompletionToken failToken{};
                        IND_CHECK(!device.Submit(sd, nullptr, &failToken) && !failToken && submitFaultTriggered,
                                  "M23-A2 9c QueueSubmit failure reported cleanly with null completion token");
                    }

                    const auto state = device.GetStateSnapshot();
                    const auto& firstError = device.GetFirstError();
                    IND_CHECK(state.State == RHIDeviceState::Stopping && !device.CanSubmit() &&
                              firstError && firstError->Operation == "QueueSubmit" &&
                              firstError->SubmissionAmbiguous,
                              "M23-A2 9c failed submit marks device Stopping and records ambiguous submit error");
                    IND_CHECK(device.GetResources().IsInUse(cmdLease) &&
                              device.GetResources().IsInUse(argLease) &&
                              device.GetResources().IsInUse(countLease) &&
                              device.GetResources().IsInUse(lookupLease) &&
                              device.GetResources().IsInUse(recLease) &&
                              device.GetResources().IsInUse(compSetLease) &&
                              device.GetResources().IsInUse(gfxSetLease),
                              "M23-A2 9c failed submit retains command, buffer, and descriptor set leases");
                    IND_CHECK(!cmd.Submit() && !cmd.Reset(false) && !cmd.Begin() &&
                              !pool.UpdateBufferRange(compSet, 0, 0, { failBatch.GetArgumentBuffer(0)->GetUAV() }),
                              "M23-A2 9c rejects unsafe cmd resubmit, un-drained Reset(false), Begin, and pinned descriptor mutation");
                    std::cout << "  [M23-A2] GeometryIndirect ABI, Fallback & Submission Lease Protection PASS\n";
                }
            }
        }

        RHIPipelineCache::Get().Clear();
        compiler.Shutdown();

        // Test mesh PSO creation failure isolation in a clean device epoch (so 9c above stays first-error clean)
        if (caps.SupportsMeshShaderInterface && taskShaderForFaultCheck.IsValid() && meshShaderForFaultCheck.IsValid()) {
            const RHIShaderBytecode quadPSCopy = quadPS;
            const RHIShaderBytecode taskCopy = taskShaderForFaultCheck;
            const RHIShaderBytecode meshCopy = meshShaderForFaultCheck;
            device.WaitIdle();
            device.Shutdown();
            IND_CHECK(device.Init(devDesc), "Reinitialized device for M23-H2.1 PSO fault check");
            RHIPipelineLayout layout;
            nri::PipelineLayoutDesc nativeLayout{};
            nativeLayout.shaderStages = nri::StageBits::TASK_SHADER | nri::StageBits::MESH_SHADER | nri::StageBits::FRAGMENT_SHADER;
            IND_CHECK(layout.Init(nativeLayout), "M23-H2.1 fault check pipeline layout");
            RHIGraphicsPipelineDesc pDesc{};
            pDesc.Layout = &layout;
            pDesc.Shaders = { taskCopy, meshCopy, quadPSCopy };
            pDesc.Rasterizer.CullMode = nri::CullMode::NONE;
            pDesc.DepthStencil.DepthTestEnable = false;
            pDesc.DepthStencil.DepthWriteEnable = false;
            pDesc.ColorAttachmentFormats = { nri::Format::RGBA8_UNORM };

            auto& pipelines = RHIPipelineCache::Get();
            pipelines.Clear();
            {
                ScopedRHIFault fault([](std::string_view name) -> std::optional<nri::Result> {
                    if (name == "CreateGraphicsPipeline") return nri::Result::FAILURE;
                    return {};
                });
                IND_CHECK(!pipelines.GetOrCreateGraphicsPipeline(pDesc),
                          "Report mesh PSO failure to the indexed route owner");
            }
            const auto& psoErr = device.GetFirstError();
            IND_CHECK(psoErr && psoErr->Operation == "CreateGraphicsPipeline" && device.CanCreateResources(),
                      "Recoverable mesh PSO failure records CreateGraphicsPipeline without stopping device");
            IND_CHECK(pipelines.GetOrCreateGraphicsPipeline(pDesc) != nullptr,
                      "Create native task/mesh graphics pipeline after recoverable PSO failure");
            pipelines.Clear();
        }
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Log::Init();
    RHIType backend = RHIType::Direct3D12;
    if (argc > 1 && argv[1]) {
        std::string arg = argv[1];
        std::transform(arg.begin(), arg.end(), arg.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (arg == "vulkan" || arg == "vk") {
            backend = RHIType::Vulkan;
        } else if (arg == "dx12" || arg == "d3d12") {
            backend = RHIType::Direct3D12;
        } else {
            std::cerr << "Usage: KiteRHIIndirectTests [dx12|vulkan]\n";
            return 2;
        }
    }

    bool ok = RunAllTests(backend);
    auto& device = RHIDevice::Get();
    if (device.IsInitialized()) {
        device.WaitIdle();
        device.Shutdown();
    }
    if (GetRHIValidationErrorCount() != 0) {
        std::cerr << "[RHI INDIRECT TEST FAIL] Validation reported " << GetRHIValidationErrorCount() << " errors\n";
        ok = false;
    }
    std::cout << "[RHIIndirectFoundation] " << (backend == RHIType::Vulkan ? "vulkan" : "dx12") << " "
              << (ok ? "PASS" : "FAIL") << "\n";
    return ok ? 0 : 1;
}
