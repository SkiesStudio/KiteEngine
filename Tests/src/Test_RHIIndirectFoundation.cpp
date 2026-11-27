#include <Axle/Log.hpp>
#include <Axle/RenderGraph.hpp>
#include <Axle/RHI/RHIBarrier.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDescriptorPool.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIDiagnostics.hpp>
#include <Axle/RHI/RHIIndirectCommandBatch.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHITexture.hpp>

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

using namespace Axle;
using namespace Axle::RHI;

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

        RHIPipelineCache::Get().Clear();
        compiler.Shutdown();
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
            std::cerr << "Usage: AxleRHIIndirectTests [dx12|vulkan]\n";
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
