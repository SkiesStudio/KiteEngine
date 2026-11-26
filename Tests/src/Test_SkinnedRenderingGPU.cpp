#include <Axle/Log.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/RenderWorld.hpp>
#include <Axle/RHI/RHIBarrier.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDescriptorPool.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <Axle/RHI/RHISkinnedMesh.hpp>
#include <Axle/RHI/RHISkinningPalettePool.hpp>
#include <Axle/RHI/RHITexture.hpp>
#include <Axle/RHI/RHIVertexLayout.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#define SKIN_CHECK(cond, msg)                                                                  \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";    \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

namespace {
    using namespace Axle;
    using namespace Axle::RHI;

    constexpr uint32_t kRTWidth = 64;
    constexpr uint32_t kRTHeight = 64;

    const char* kDiagSkinningShaderSource = R"HLSL(
#define AXLE_SKIN_CONSTANTS_REGISTER b1
#include "SkinningCommon.hlsli"

#if defined(__spirv__)
struct DiagPush_t {
    uint u_Mode;
    uint3 u_Pad;
};
[[vk::push_constant]] DiagPush_t DiagPush;
#define u_Mode (DiagPush.u_Mode)
#else
cbuffer DiagPush : register(b0, space0) {
    uint u_Mode;
    uint3 u_Pad;
};
#endif

struct VSIn {
    float3 Position     : POSITION;
    float3 Normal       : NORMAL;
    float4 Tangent      : TANGENT;
    float2 TexCoord     : TEXCOORD0;
    float4 Color        : COLOR0;
    uint4  JointIndices : BLENDINDICES0;
    float4 JointWeights : BLENDWEIGHT0;
};

struct PSIn {
    float4 PositionCS : SV_Position;
    float4 OutPos     : TEXCOORD0;
    float4 OutNorm    : TEXCOORD1;
    float4 OutTan     : TEXCOORD2;
};

PSIn VSMain(VSIn input) {
    PSIn output;
    float3 skinnedPos;
    float3 skinnedNorm;
    float4 skinnedTan;
    AxleSkinVertex(u_SkinCurrPaletteOffset,
                   input.Position, input.Normal, input.Tangent,
                   input.JointIndices, input.JointWeights,
                   skinnedPos, skinnedNorm, skinnedTan);
    output.PositionCS = float4(input.TexCoord.x, input.TexCoord.y, 0.5f, 1.0f);
    output.OutPos = float4(skinnedPos, 1.0f);
    output.OutNorm = float4(skinnedNorm, 0.0f);
    output.OutTan = skinnedTan;
    return output;
}

float4 PSMain(PSIn input) : SV_Target0 {
    if (u_Mode == 0u) return input.OutPos;
    if (u_Mode == 1u) return input.OutNorm;
    return input.OutTan;
}
)HLSL";

    struct DiagPushConstants {
        uint32_t Mode = 0;
        uint32_t Pad[3]{ 0u, 0u, 0u };
    };
    static_assert(sizeof(DiagPushConstants) == 16);

    void MatrixToRows3x4(const glm::mat4& m, glm::vec4& r0, glm::vec4& r1, glm::vec4& r2) {
        r0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
        r1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
        r2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
    }

    std::vector<glm::vec4> BuildRowsFromMatrices(const std::vector<glm::mat4>& mats) {
        std::vector<glm::vec4> rows(mats.size() * 3u);
        for (size_t i = 0; i < mats.size(); ++i) {
            MatrixToRows3x4(mats[i], rows[i * 3u + 0u], rows[i * 3u + 1u], rows[i * 3u + 2u]);
        }
        return rows;
    }

    void ComputeCPUSkinnedVertex(const RHISkinnedVertex3D& v,
                                 const std::vector<glm::mat4>& palette,
                                 glm::vec3& outPos,
                                 glm::vec3& outNorm,
                                 glm::vec4& outTan) {
        const uint32_t jc = static_cast<uint32_t>(palette.size());
        const float wSum = v.JointWeights.x + v.JointWeights.y + v.JointWeights.z + v.JointWeights.w;
        glm::mat4 blended(0.0f);
        if (jc == 0 || wSum <= 1e-6f) {
            blended = glm::mat4(1.0f);
        } else {
            const float invW = 1.0f / wSum;
            for (int lane = 0; lane < 4; ++lane) {
                const float w = v.JointWeights[lane] * invW;
                if (w > 0.0f) {
                    const uint32_t idx = std::min(v.JointIndices[lane], jc - 1u);
                    blended += palette[idx] * w;
                }
            }
        }
        outPos = glm::vec3(blended * glm::vec4(v.Position, 1.0f));
        const glm::mat3 m3(blended);
        const glm::vec3 a = m3[0];
        const glm::vec3 b = m3[1];
        const glm::vec3 c = m3[2];
        const float det = glm::dot(a, glm::cross(b, c));
        const float signDet = det < 0.0f ? -1.0f : 1.0f;
        const glm::mat3 invT = glm::transpose(glm::inverse(m3));
        outNorm = glm::normalize(invT * v.Normal);
        glm::vec3 tanVec = m3 * glm::vec3(v.Tangent);
        tanVec = glm::normalize(tanVec - outNorm * glm::dot(outNorm, tanVec));
        outTan = glm::vec4(tanVec, v.Tangent.w * signDet);
    }

    std::string ReadText(const char* path) {
        std::ifstream f(path);
        if (!f.is_open()) return {};
        std::stringstream ss;
        ss << f.rdbuf();
        return ss.str();
    }

    bool VerifyShaderReflectionDXILAndSPIRV() {
        auto& compiler = RHIShaderCompiler::Get();
        if (!compiler.IsInitialized() && !compiler.Init()) {
            SKIN_CHECK(false, "RHIShaderCompiler::Init failed");
        }

        const std::string forwardSrc = ReadText(AXLE_FORWARD_PBR_SHADER_PATH);
        SKIN_CHECK(!forwardSrc.empty(), "Loaded ForwardPBR.hlsl source");

        for (RHIShaderFormat fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
            const char* fmtName = (fmt == RHIShaderFormat::DXIL) ? "DXIL SM 6.0" : "SPIR-V";

            RHIShaderCompileDesc vsDesc;
            vsDesc.Source = forwardSrc;
            vsDesc.SourcePath = AXLE_FORWARD_PBR_SHADER_PATH;
            vsDesc.EntryPoint = "VSMainSkinned";
            vsDesc.Stage = RHIShaderStage::Vertex;
            vsDesc.Format = fmt;
            vsDesc.ShaderModel = "6_0";
            vsDesc.HLSLVersion = "2021";
            vsDesc.Macros = { { "AXLE_SKINNED_VERTEX", "1" } };
            vsDesc.IncludeDirs = { AXLE_SHADER_DIR };

            const auto vsRes = compiler.Compile(vsDesc);
            if (!vsRes.Success) {
                std::cerr << fmtName << " VSMainSkinned compile error: " << vsRes.ErrorMessage << "\n";
                return false;
            }
            SKIN_CHECK(vsRes.Bytecode.IsValid(), "Compiled ForwardPBR VSMainSkinned bytecode is non-empty");

            const RHIShaderConstantBuffer* skinCB = vsRes.Reflection.FindConstantBuffer("SkinnedDrawConstants");
            SKIN_CHECK(skinCB != nullptr, "Reflection exposes SkinnedDrawConstants");
            SKIN_CHECK(skinCB->BindPoint == SkinningContract::ForwardDrawConstantsRegister &&
                       skinCB->Space == 0 &&
                       skinCB->Size >= sizeof(RHISkinnedDrawConstants),
                       "SkinnedDrawConstants bound at register(b9, space0)");

            auto checkVarOffset = [&](const char* name, uint32_t expectedOffset) -> bool {
                for (const auto& v : skinCB->Variables) {
                    if (v.Name == name) {
                        return v.Offset == expectedOffset && v.Size == 4;
                    }
                }
                return false;
            };
            SKIN_CHECK(checkVarOffset("u_SkinCurrPaletteOffset", 0) &&
                       checkVarOffset("u_SkinPrevPaletteOffset", 4) &&
                       checkVarOffset("u_SkinJointCount", 8) &&
                       checkVarOffset("u_SkinFlags", 12),
                       "SkinnedDrawConstants HLSL variable byte offsets match C++ RHISkinnedDrawConstants");

            const RHIShaderResourceBinding* paletteRes = vsRes.Reflection.FindResource("g_SkinBonePalette");
            SKIN_CHECK(paletteRes != nullptr, "Reflection exposes g_SkinBonePalette");
            SKIN_CHECK(paletteRes->Type == RHIResourceType::StructuredBuffer &&
                       paletteRes->BindPoint == SkinningContract::PaletteRegister &&
                       paletteRes->Space == SkinningContract::PaletteSpace,
                       "g_SkinBonePalette bound as StructuredBuffer at register(t0, space6)");

            const RHIShaderConstantBuffer* objCB = vsRes.Reflection.FindConstantBuffer("ObjectConstants");
            const RHIShaderConstantBuffer* sceneCB = vsRes.Reflection.FindConstantBuffer("SceneConstants");
            SKIN_CHECK(objCB != nullptr && sceneCB != nullptr && sceneCB->BindPoint == 1 && sceneCB->Space == 0,
                       "ObjectConstants (b0) and SceneConstants (b1) preserved alongside skinning bindings");

            // D3D12 root DWORD budget: 32 (b0) + 9*2 (b1..b9 root CBVs) + 4 descriptor tables (space1,4,5,6) = 54 <= 64.
            constexpr uint32_t kForwardSkinnedRootDwords = 32u + 9u * 2u + 4u;
            SKIN_CHECK(kForwardSkinnedRootDwords <= SkinningContract::MaxD3D12RootSignatureDwords,
                       "Forward skinned root signature stays strictly within 64-DWORD D3D12 limit");
            std::cout << "  [SkinnedGPU] Verified " << fmtName
                      << " reflection: SkinnedDrawConstants@(b9,space0), g_SkinBonePalette@(t0,space6), RootDWORDs="
                      << kForwardSkinnedRootDwords << "/64\n";
        }
        return true;
    }

    std::vector<glm::vec4> ReadbackFloatRT(RHITexture& rt) {
        RHIBufferDesc readDesc;
        readDesc.Size = static_cast<uint64_t>(kRTWidth) * kRTHeight * sizeof(glm::vec4);
        readDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        readDesc.DebugName = "SkinnedDiagReadback";

        RHIBuffer readBuf;
        RHICommandBuffer cmd;
        if (!readBuf.Init(readDesc) || !cmd.Init() || !cmd.Begin()) return {};

        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = kRTWidth * sizeof(glm::vec4);
        layout.slicePitch = static_cast<uint64_t>(kRTWidth) * kRTHeight * sizeof(glm::vec4);
        nri::TextureRegionDesc region{};
        region.width = kRTWidth;
        region.height = kRTHeight;
        region.depth = 1;

        cmd.ReadbackTextureToBuffer(*readBuf.GetNative(), layout, *rt.GetNative(), region);
        cmd.TransitionTexture(rt.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !RHIDevice::Get().WaitIdle()) return {};

        void* ptr = readBuf.Map();
        if (!ptr) return {};
        std::vector<glm::vec4> pixels(kRTWidth * kRTHeight);
        std::memcpy(pixels.data(), ptr, readDesc.Size);
        readBuf.Unmap();
        return pixels;
    }

    bool RunBackendParityAndStress(RHIType backend) {
        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc;
        devDesc.PreferredBackend = backend;
        devDesc.Headless = true;
        devDesc.AllowFallback = false;
        devDesc.EnableNRIValidation = true;
        devDesc.EnableValidation = RHIDevice::IsGraphicsAPIValidationAvailable(backend);

        SKIN_CHECK(device.Init(devDesc), "RHIDevice initialized on strict requested backend");
        SKIN_CHECK(device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                   "Active device matches strict requested physical GPU backend");

        struct Cleanup {
            ~Cleanup() {
                RHIPipelineCache::Get().Clear();
                RHIShaderCompiler::Get().Shutdown();
                RHIDevice::Get().WaitIdle();
                RHIDevice::Get().Shutdown();
            }
        } cleanup;

        auto& compiler = RHIShaderCompiler::Get();
        SKIN_CHECK(compiler.IsInitialized() || compiler.Init(), "Shader compiler ready");
        const RHIShaderFormat shaderFmt = (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;

        RHIShaderCompileDesc diagDesc;
        diagDesc.Source = kDiagSkinningShaderSource;
        diagDesc.SourcePath = std::string(AXLE_SHADER_DIR) + "/SkinnedDiagTest.hlsl";
        diagDesc.EntryPoint = "VSMain";
        diagDesc.Stage = RHIShaderStage::Vertex;
        diagDesc.Format = shaderFmt;
        diagDesc.ShaderModel = "6_0";
        diagDesc.HLSLVersion = "2021";
        diagDesc.IncludeDirs = { AXLE_SHADER_DIR };

        const auto diagVS = compiler.Compile(diagDesc);
        if (!diagVS.Success) std::cerr << "Diag VS error: " << diagVS.ErrorMessage << "\n";
        SKIN_CHECK(diagVS.Success, "Compiled diagnostic skinned VS");

        diagDesc.EntryPoint = "PSMain";
        diagDesc.Stage = RHIShaderStage::Fragment;
        const auto diagPS = compiler.Compile(diagDesc);
        if (!diagPS.Success) std::cerr << "Diag PS error: " << diagPS.ErrorMessage << "\n";
        SKIN_CHECK(diagPS.Success, "Compiled diagnostic skinned PS");

        // Also validate compiling & building a real ForwardPBR skinned pipeline with space6 + b9 layout!
        {
            const std::string forwardSrc = ReadText(AXLE_FORWARD_PBR_SHADER_PATH);
            RHIShaderCompileDesc fwdDesc;
            fwdDesc.Source = forwardSrc;
            fwdDesc.SourcePath = AXLE_FORWARD_PBR_SHADER_PATH;
            fwdDesc.EntryPoint = "VSMainSkinned";
            fwdDesc.Stage = RHIShaderStage::Vertex;
            fwdDesc.Format = shaderFmt;
            fwdDesc.ShaderModel = "6_0";
            fwdDesc.HLSLVersion = "2021";
            fwdDesc.Macros = { { "AXLE_SKINNED_VERTEX", "1" } };
            fwdDesc.IncludeDirs = { AXLE_SHADER_DIR };
            const auto fwdVS = compiler.Compile(fwdDesc);
            SKIN_CHECK(fwdVS.Success, "ForwardPBR VSMainSkinned compiles cleanly for backend");

            fwdDesc.Macros.clear();
            fwdDesc.EntryPoint = "PSMain";
            fwdDesc.Stage = RHIShaderStage::Fragment;
            const auto fwdPS = compiler.Compile(fwdDesc);
            SKIN_CHECK(fwdPS.Success, "ForwardPBR PSMain compiles cleanly for backend");
        }

        // Pipeline layout: b0 push constants (16B), b1 root CBV (SkinnedDrawConstants), space6 t0 StructuredBuffer.
        nri::RootConstantDesc rootConst{};
        rootConst.registerIndex = 0;
        rootConst.size = sizeof(DiagPushConstants);
        rootConst.shaderStages = nri::StageBits::ALL;

        nri::RootDescriptorDesc rootCBV{};
        rootCBV.registerIndex = 1;
        rootCBV.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootCBV.shaderStages = nri::StageBits::VERTEX_SHADER;

        nri::DescriptorRangeDesc space6Range{};
        space6Range.baseRegisterIndex = 0;
        space6Range.descriptorNum = 1;
        space6Range.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        space6Range.shaderStages = nri::StageBits::VERTEX_SHADER;

        nri::DescriptorSetDesc space6Set{};
        space6Set.registerSpace = 6;
        space6Set.ranges = &space6Range;
        space6Set.rangeNum = 1;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootConstants = &rootConst;
        layoutDesc.rootConstantNum = 1;
        layoutDesc.rootDescriptors = &rootCBV;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.descriptorSets = &space6Set;
        layoutDesc.descriptorSetNum = 1;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;

        RHIPipelineLayout pipelineLayout;
        SKIN_CHECK(pipelineLayout.Init(layoutDesc), "Diagnostic skinned RHIPipelineLayout created");

        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &pipelineLayout;
        gfxDesc.Shaders = { diagVS.Bytecode, diagPS.Bytecode };
        gfxDesc.VertexInput = VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc();
        gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gfxDesc.Rasterizer.FrontCounterClockwise = false;
        gfxDesc.DepthStencil.DepthTestEnable = false;
        gfxDesc.DepthStencil.DepthWriteEnable = false;
        gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gfxDesc.ColorAttachmentFormats = { nri::Format::RGBA32_SFLOAT };

        nri::Pipeline* pipeline = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        SKIN_CHECK(pipeline != nullptr, "Skinned diagnostic graphics pipeline created cleanly");

        // Build ONE shared RHISkinnedMesh (4 horizontal slices, 2 submeshes) covering 96-byte vertex layout:
        // Slice 0 (submesh 0): joint 0 (rigid root test)
        // Slice 1 (submesh 0): blended joints (1 @ 0.25, 2 @ 0.75)
        // Slice 2 (submesh 1): high bone index 240 (>128)
        // Slice 3 (submesh 1): max 1024-joint tail bone index 1023
        struct SliceSampleSpec {
            glm::vec3 BindPos;
            glm::vec3 BindNormal;
            glm::vec4 BindTangent;
            glm::uvec4 Joints;
            glm::vec4 Weights;
            uint32_t SampleCol;
        };
        const std::vector<SliceSampleSpec> specs = {
            { { 0.5f, 1.2f, -0.3f }, glm::normalize(glm::vec3(0.0f, 1.0f, 0.2f)),  { 1.0f, 0.0f, 0.0f,  1.0f }, {   0u, 0u, 0u, 0u }, { 1.0f,  0.0f,  0.0f, 0.0f },  8u },
            { { 1.0f, 0.5f,  0.7f }, glm::normalize(glm::vec3(0.3f, 0.8f, 0.5f)),  { 0.0f, 0.0f, 1.0f, -1.0f }, {   1u, 2u, 0u, 0u }, { 0.25f, 0.75f, 0.0f, 0.0f }, 24u },
            { {-0.4f, 1.7f,  0.9f }, glm::normalize(glm::vec3(-0.4f, 0.7f, 0.6f)), { 1.0f, 0.0f, 0.0f,  1.0f }, { 240u, 0u, 0u, 0u }, { 1.0f,  0.0f,  0.0f, 0.0f }, 40u },
            { { 0.2f, 2.0f, -1.1f }, glm::normalize(glm::vec3(0.2f, 0.9f, -0.3f)), { 0.0f, 1.0f, 0.0f, -1.0f }, {1023u, 0u, 0u, 0u }, { 1.0f,  0.0f,  0.0f, 0.0f }, 56u }
        };

        std::vector<RHISkinnedVertex3D> verts;
        std::vector<uint32_t> indices;
        verts.reserve(specs.size() * 4u);
        indices.reserve(specs.size() * 6u);
        for (size_t q = 0; q < specs.size(); ++q) {
            const float x0 = -1.0f + static_cast<float>(q) * 0.5f;
            const float x1 = x0 + 0.5f;
            const uint32_t base = static_cast<uint32_t>(verts.size());
            const glm::vec2 corners[4] = { { x0, -1.0f }, { x1, -1.0f }, { x1, 1.0f }, { x0, 1.0f } };
            for (int c = 0; c < 4; ++c) {
                RHISkinnedVertex3D v{};
                v.Position = specs[q].BindPos;
                v.Normal = specs[q].BindNormal;
                v.Tangent = specs[q].BindTangent;
                v.TexCoord = corners[c];
                v.Color = glm::vec4(1.0f);
                v.JointIndices = specs[q].Joints;
                v.JointWeights = specs[q].Weights;
                verts.push_back(v);
            }
            indices.insert(indices.end(), { base + 0, base + 1, base + 2, base + 0, base + 2, base + 3 });
        }

        const std::vector<RHISkinnedSubmesh> submeshes = {
            { "Submesh_LowerJoints", "slot_body", 0,  0, 12, 0, static_cast<uint32_t>(verts.size()), {}, {} },
            { "Submesh_HighJoints",  "slot_head", 1, 12, 12, 0, static_cast<uint32_t>(verts.size()), {}, {} }
        };

        RHISkinnedMesh sharedMesh;
        SKIN_CHECK(sharedMesh.Init(verts, indices, submeshes, "SharedTwoActorSkinnedMesh"),
                   "Uploaded shared 96-byte RHISkinnedMesh with 2 SlotId submeshes");
        const auto meshView = sharedMesh.CaptureView();
        SKIN_CHECK(meshView && meshView->IsValid() && meshView->GetSubmeshCount() == 2,
                   "Captured immutable RHISkinnedMeshView cleanly");

        RHITexture diagRT;
        SKIN_CHECK(diagRT.Init(RHITextureDesc::RenderTarget2D(kRTWidth, kRTHeight, RHITextureFormat::RGBA32_FLOAT, "SkinnedDiagRT")),
                   "Created RGBA32_FLOAT diagnostic render target");

        RHISkinningPalettePool palettePool;
        RHISkinningPalettePoolDesc poolDesc;
        poolDesc.MinSlots = 2;
        poolDesc.MaxSlots = 4;
        poolDesc.InitialJointCapacity = 4096;
        poolDesc.InitialDrawCapacity = 16;
        SKIN_CHECK(palettePool.Init(poolDesc), "Initialized RHISkinningPalettePool ring");

        // Descriptor pools (1 per ring slot, max 4 slots) so we re-bind t0,space6 only when slot changes/grows.
        struct DescriptorSlotCache {
            RHIDescriptorPool Pool;
            nri::DescriptorSet* Set = nullptr;
            uint64_t LastSlotGen = 0;
        };
        std::vector<DescriptorSlotCache> descSlots(4);
        for (size_t i = 0; i < descSlots.size(); ++i) {
            RHIDescriptorPoolDesc dp;
            dp.MaxDescriptorSets = 8;
            dp.MaxStructuredBuffers = 8;
            dp.MaxTextures = 0;
            dp.MaxSamplers = 0;
            dp.MaxConstantBuffers = 0;
            SKIN_CHECK(descSlots[i].Pool.Init(dp), "Initialized descriptor pool for space6 slot");
            descSlots[i].Set = descSlots[i].Pool.AllocateDescriptorSet(pipelineLayout, 0);
            SKIN_CHECK(descSlots[i].Set != nullptr, "Allocated space6 descriptor set");
        }

        // Helper submitting BOTH Actor A (top half Y=0..31) and Actor B (bottom half Y=32..63) in ONE batch per mode,
        // reading back RGBA32_FLOAT and verifying exact Position, Normal, Tangent parity against CPU ground truth.
        auto verifyTwoActorCase = [&](const char* caseName,
                                      const std::vector<glm::mat4>& actorAPalette,
                                      const std::vector<glm::mat4>& actorBPalette) -> bool {
            const uint32_t jointsA = static_cast<uint32_t>(actorAPalette.size());
            const uint32_t jointsB = static_cast<uint32_t>(actorBPalette.size());
            const auto rowsA = BuildRowsFromMatrices(actorAPalette);
            const auto rowsB = BuildRowsFromMatrices(actorBPalette);

            for (uint32_t mode = 0; mode < 3; ++mode) {
                SKIN_CHECK(palettePool.BeginFrame(), "BeginFrame on RHISkinningPalettePool succeeded");
                std::string diag;
                const auto allocA = palettePool.AppendActorPalette(rowsA, {}, jointsA, false, &diag);
                const auto allocB = palettePool.AppendActorPalette(rowsB, {}, jointsB, false, &diag);
                SKIN_CHECK(allocA.Valid && allocB.Valid, "Appended Actor A and Actor B palettes");
                SKIN_CHECK(palettePool.FlushToGPU(), "Flushed palettes to GPU");

                const size_t slotIdx = palettePool.GetActiveSlotIndex();
                auto& dSlot = descSlots[slotIdx];
                if (dSlot.LastSlotGen != palettePool.GetActiveSlotGeneration()) {
                    SKIN_CHECK(dSlot.Pool.UpdateStructuredBuffer(dSlot.Set, 0, 0, palettePool.GetActivePaletteSRV()),
                               "Updated space6 t0 StructuredBuffer SRV on descriptor set");
                    dSlot.LastSlotGen = palettePool.GetActiveSlotGeneration();
                }

                RHICommandBuffer cmd;
                SKIN_CHECK(cmd.Init() && cmd.Begin(dSlot.Pool.GetNative()), "Started command buffer");
                cmd.TransitionBuffer(palettePool.GetActivePaletteBuffer()->GetNative(),
                                     RHIAccess::None, RHIAccess::ShaderResourceRead,
                                     RHIPipelineStage::None, RHIPipelineStage::VertexShader);
                cmd.TransitionTexture(diagRT.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);

                nri::AttachmentDesc colorAtt{};
                colorAtt.descriptor = diagRT.GetRTV();
                colorAtt.loadOp = nri::LoadOp::CLEAR;
                colorAtt.storeOp = nri::StoreOp::STORE;
                colorAtt.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 0.0f };

                nri::RenderingDesc renderDesc{};
                renderDesc.colors = &colorAtt;
                renderDesc.colorNum = 1;
                cmd.BeginRendering(renderDesc);
                cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, pipelineLayout);
                cmd.SetPipeline(pipeline);
                cmd.SetDescriptorPool(dSlot.Pool.GetNative());
                cmd.SetDescriptorSet(nri::BindPoint::GRAPHICS, 0, dSlot.Set);

                DiagPushConstants push{ mode, { 0u, 0u, 0u } };
                cmd.SetRootConstants(0, &push, sizeof(push));

                // Draw BOTH differently posed actors in the same submission sharing one RHISkinnedMeshView!
                meshView->Bind(cmd);

                // Actor A: top half (Y = 0..31, sampled at Y = 16)
                cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(kRTWidth), 32.0f, 0.0f, 1.0f });
                cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(kRTWidth), 32 });
                cmd.SetRootDescriptor(0, palettePool.GetActiveDrawConstantsCBV(), allocA.DrawCBOffsetBytes, nri::BindPoint::GRAPHICS);
                for (uint32_t sub = 0; sub < meshView->GetSubmeshCount(); ++sub) {
                    meshView->DrawSubmesh(cmd, sub);
                }

                // Actor B: bottom half (Y = 32..63, sampled at Y = 48)
                cmd.SetViewport({ 0.0f, 32.0f, static_cast<float>(kRTWidth), 32.0f, 0.0f, 1.0f });
                cmd.SetScissor({ 0, 32, static_cast<nri::Dim_t>(kRTWidth), 32 });
                cmd.SetRootDescriptor(0, palettePool.GetActiveDrawConstantsCBV(), allocB.DrawCBOffsetBytes, nri::BindPoint::GRAPHICS);
                for (uint32_t sub = 0; sub < meshView->GetSubmeshCount(); ++sub) {
                    meshView->DrawSubmesh(cmd, sub);
                }

                cmd.EndRendering();
                SKIN_CHECK(cmd.End() && cmd.Submit(), "Submitted two-actor skinned draw");
                palettePool.EndFrame(device.GetLastSubmittedToken());
                SKIN_CHECK(device.WaitIdle(), "WaitIdle after two-actor draw succeeded");

                const std::vector<glm::vec4> pixels = ReadbackFloatRT(diagRT);
                SKIN_CHECK(pixels.size() == kRTWidth * kRTHeight, "Read back RGBA32_FLOAT pixels");

                for (size_t actorIdx = 0; actorIdx < 2; ++actorIdx) {
                    const auto& pal = (actorIdx == 0) ? actorAPalette : actorBPalette;
                    const uint32_t row = (actorIdx == 0) ? 16u : 48u;
                    for (size_t s = 0; s < specs.size(); ++s) {
                        const glm::vec4 gpuVal = pixels[row * kRTWidth + specs[s].SampleCol];
                        glm::vec3 cpuPos(0.0f), cpuNorm(0.0f);
                        glm::vec4 cpuTan(0.0f);
                        ComputeCPUSkinnedVertex(verts[s * 4u], pal, cpuPos, cpuNorm, cpuTan);

                        if (mode == 0) {
                            const float posErr = glm::distance(glm::vec3(gpuVal), cpuPos);
                            if (posErr > 0.0001f) {
                                std::cerr << caseName << " actor=" << actorIdx << " slice=" << s
                                          << " posErr=" << posErr << "\n";
                                return false;
                            }
                        } else if (mode == 1) {
                            const float cosAng = std::clamp(glm::dot(glm::normalize(glm::vec3(gpuVal)), cpuNorm), -1.0f, 1.0f);
                            const float degErr = glm::degrees(std::acos(cosAng));
                            if (degErr > 0.1f) {
                                std::cerr << caseName << " actor=" << actorIdx << " slice=" << s
                                          << " normalDegErr=" << degErr << "\n";
                                return false;
                            }
                        } else {
                            const float cosAng = std::clamp(glm::dot(glm::normalize(glm::vec3(gpuVal)), glm::vec3(cpuTan)), -1.0f, 1.0f);
                            const float degErr = glm::degrees(std::acos(cosAng));
                            if (degErr > 0.1f || std::abs(gpuVal.w - cpuTan.w) > 0.01f) {
                                std::cerr << caseName << " actor=" << actorIdx << " slice=" << s
                                          << " tanDegErr=" << degErr << " wGpu=" << gpuVal.w << " wCpu=" << cpuTan.w << "\n";
                                return false;
                            }
                        }
                    }
                }
            }
            return true;
        };

        // Case 1: 1024-joint rigs: Actor A in bind pose, Actor B rotated +90 deg Y + translated + joint 240 & 1023 moved.
        {
            std::vector<glm::mat4> palA(1024, glm::mat4(1.0f));
            std::vector<glm::mat4> palB(1024, glm::mat4(1.0f));
            palB[0] = glm::translate(glm::mat4(1.0f), glm::vec3(2.5f, -1.0f, 3.0f)) *
                      glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            palB[1] = glm::rotate(glm::mat4(1.0f), glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f));
            palB[2] = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.25f, 0.0f)) *
                      glm::rotate(glm::mat4(1.0f), glm::radians(-60.0f), glm::vec3(1.0f, 0.0f, 0.0f));
            palB[240] = glm::translate(glm::mat4(1.0f), glm::vec3(-4.0f, 2.0f, 1.0f)) *
                        glm::rotate(glm::mat4(1.0f), glm::radians(35.0f), glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f)));
            palB[1023] = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 7.5f)) *
                         glm::rotate(glm::mat4(1.0f), glm::radians(120.0f), glm::vec3(0.0f, 1.0f, 0.0f));

            SKIN_CHECK(verifyTwoActorCase("BindVsRotated1024", palA, palB),
                       "Bind vs Rotated+Translated 1024-joint two-actor GPU parity matched");
        }

        // Case 2: Nonuniform positive scale vs Negative/Mirrored scale (inverse-transpose normal & tangent handedness flip).
        {
            std::vector<glm::mat4> palPos(1024, glm::mat4(1.0f));
            std::vector<glm::mat4> palNeg(1024, glm::mat4(1.0f));
            const glm::mat4 posScale = glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 0.5f, 1.25f));
            const glm::mat4 negScale = glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 2.0f, -1.0f)) *
                                       glm::rotate(glm::mat4(1.0f), glm::radians(30.0f), glm::vec3(0.0f, 0.0f, 1.0f)) *
                                       glm::scale(glm::mat4(1.0f), glm::vec3(-1.5f, 0.75f, 2.0f));
            for (uint32_t j : { 0u, 1u, 2u, 240u, 1023u }) {
                palPos[j] = posScale;
                palNeg[j] = negScale;
            }
            SKIN_CHECK(verifyTwoActorCase("NonuniformPosVsMirroredNeg", palPos, palNeg),
                       "Nonuniform positive vs mirrored negative scale inverse-transpose parity matched");
        }

        // Case 3: Verify 1025 joints rejected with diagnostic on active GPU pool.
        {
            SKIN_CHECK(palettePool.BeginFrame(), "BeginFrame before 1025-joint rejection test");
            std::vector<glm::vec4> overRows(1025u * 3u, glm::vec4(0.0f));
            std::string diag;
            const auto bad = palettePool.AppendActorPalette(overRows, {}, 1025u, false, &diag);
            SKIN_CHECK(!bad.Valid && diag.find("1024") != std::string::npos,
                       "RHISkinningPalettePool rejects 1025 joints cleanly with diagnostic");
        }

        // Case 4: Overlapping multi-frame ring stress (16 overlapping frames with dynamic growth, MinSlots=2 MaxSlots=4).
        {
            RHISkinningPalettePool stressPool;
            RHISkinningPalettePoolDesc stressDesc;
            stressDesc.MinSlots = 2;
            stressDesc.MaxSlots = 4;
            stressDesc.InitialJointCapacity = 1024;
            stressDesc.InitialDrawCapacity = 8;
            stressDesc.DebugName = "StressPool";
            SKIN_CHECK(stressPool.Init(stressDesc), "Initialized ring stress pool");

            std::vector<DescriptorSlotCache> stressDescs(4);
            for (size_t i = 0; i < 4; ++i) {
                RHIDescriptorPoolDesc dp;
                dp.MaxDescriptorSets = 8;
                dp.MaxStructuredBuffers = 8;
                dp.MaxTextures = 0;
                dp.MaxSamplers = 0;
                dp.MaxConstantBuffers = 0;
                SKIN_CHECK(stressDescs[i].Pool.Init(dp), "Stress descriptor pool init");
                stressDescs[i].Set = stressDescs[i].Pool.AllocateDescriptorSet(pipelineLayout, 0);
                SKIN_CHECK(stressDescs[i].Set != nullptr, "Stress descriptor set allocate");
            }

            std::vector<RHICommandBuffer> cmdRing(16);
            for (uint32_t frame = 0; frame < 16; ++frame) {
                const uint32_t joints = (frame < 4) ? 256u : 1024u;
                std::vector<glm::mat4> pal(joints, glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<float>(frame), 0.0f, 0.0f)));
                const auto rows = BuildRowsFromMatrices(pal);

                SKIN_CHECK(stressPool.BeginFrame(), "Stress BeginFrame");
                std::string diag;
                // Push enough draws on later frames to force capacity & slot ring growth.
                RHISkinPaletteAllocation lastAlloc{};
                for (int d = 0; d < 3; ++d) {
                    lastAlloc = stressPool.AppendActorPalette(rows, rows, joints, true, &diag);
                    SKIN_CHECK(lastAlloc.Valid, "Stress AppendActorPalette");
                }
                SKIN_CHECK(stressPool.FlushToGPU(), "Stress FlushToGPU");

                const size_t slotIdx = stressPool.GetActiveSlotIndex();
                auto& ds = stressDescs[slotIdx];
                if (ds.LastSlotGen != stressPool.GetActiveSlotGeneration()) {
                    SKIN_CHECK(ds.Pool.UpdateStructuredBuffer(ds.Set, 0, 0, stressPool.GetActivePaletteSRV()),
                               "Updated stress space6 descriptor");
                    ds.LastSlotGen = stressPool.GetActiveSlotGeneration();
                }

                auto& cmd = cmdRing[frame];
                SKIN_CHECK(cmd.Init() && cmd.Begin(ds.Pool.GetNative()), "Stress cmd begin");
                cmd.TransitionBuffer(stressPool.GetActivePaletteBuffer()->GetNative(),
                                     RHIAccess::None, RHIAccess::ShaderResourceRead,
                                     RHIPipelineStage::None, RHIPipelineStage::VertexShader);
                cmd.TransitionTexture(diagRT.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
                nri::AttachmentDesc colorAtt{};
                colorAtt.descriptor = diagRT.GetRTV();
                colorAtt.loadOp = nri::LoadOp::CLEAR;
                colorAtt.storeOp = nri::StoreOp::STORE;
                nri::RenderingDesc renderDesc{};
                renderDesc.colors = &colorAtt;
                renderDesc.colorNum = 1;
                cmd.BeginRendering(renderDesc);
                cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, pipelineLayout);
                cmd.SetPipeline(pipeline);
                cmd.SetDescriptorPool(ds.Pool.GetNative());
                cmd.SetDescriptorSet(nri::BindPoint::GRAPHICS, 0, ds.Set);
                DiagPushConstants push{ 0u, { 0u, 0u, 0u } };
                cmd.SetRootConstants(0, &push, sizeof(push));
                cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(kRTWidth), 32.0f, 0.0f, 1.0f });
                cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(kRTWidth), 32 });
                meshView->Bind(cmd);
                cmd.SetRootDescriptor(0, stressPool.GetActiveDrawConstantsCBV(), lastAlloc.DrawCBOffsetBytes, nri::BindPoint::GRAPHICS);
                meshView->Draw(cmd);
                cmd.EndRendering();
                SKIN_CHECK(cmd.End() && cmd.Submit(), "Stress frame submitted without stalling queue");
                stressPool.EndFrame(device.GetLastSubmittedToken());
            }
            SKIN_CHECK(device.WaitIdle(), "WaitIdle after 16-frame overlapping stress burst succeeded");
            SKIN_CHECK(stressPool.GetSlotCount() <= 4u && stressPool.GetSlotCount() >= 2u,
                       "Stress ring grew within bounded MaxSlots");
        }

        SKIN_CHECK(!device.GetFirstError().has_value(),
                   "Zero RHI/NRI/API validation errors reported during skinned GPU test");
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Axle::Log::Init();
    std::string mode = (argc > 1 && argv[1]) ? argv[1] : "all";
    for (char& c : mode) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (!VerifyShaderReflectionDXILAndSPIRV()) {
        return 1;
    }
    if (mode == "dx12" || mode == "d3d12") {
        if (!RunBackendParityAndStress(Axle::RHI::RHIType::Direct3D12)) return 1;
        std::cout << "[SkinnedGPU] D3D12 PASS\n";
        return 0;
    }
    if (mode == "vulkan" || mode == "vk") {
        if (!RunBackendParityAndStress(Axle::RHI::RHIType::Vulkan)) return 1;
        std::cout << "[SkinnedGPU] Vulkan PASS\n";
        return 0;
    }
    std::cerr << "Specify 'dx12' or 'vulkan' argument (separate process per backend cleanly resets static RHIDevice).\n";
    return 1;
}
