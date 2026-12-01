#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/Animator.hpp>
#include <Kite/Components.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Framebuffer.hpp>
#include <Kite/SkeletalGeometryCooker.hpp>
#include <Kite/GLSkeletalMeshAdapter.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PrimitiveMesh.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderCapabilities.hpp>
#include <Kite/RenderCommand.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHIObjectPicker.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderer.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/SimulationClock.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/SkinningPipeline.hpp>
#include <Kite/Window.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>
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
    using namespace Kite;
    using namespace Kite::RHI;

    constexpr uint32_t kRTWidth = 64;
    constexpr uint32_t kRTHeight = 64;

    const char* kDiagSkinningShaderSource = R"HLSL(
#define KITE_SKIN_CONSTANTS_REGISTER b1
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
    KiteSkinVertex(u_SkinCurrPaletteOffset,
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

    struct CookedSkeletalLODTestFixture {
        std::shared_ptr<Skeleton> Rig;
        std::shared_ptr<const SkeletalMesh> Mesh;
        std::shared_ptr<AnimationStateMachine> StateMachine;
        SkeletalMeshData RawDecodedData;
    };

    CookedSkeletalLODTestFixture BuildCookedSkeletalLODTestFixture() {
        CookedSkeletalLODTestFixture out{};
        auto rig = std::make_shared<Skeleton>("M23B2Rig6");
        for (int b = 0; b < 6; ++b) {
            Bone bn;
            bn.Name = "B" + std::to_string(b);
            bn.ParentID = b - 1;
            bn.HasExplicitBindTRS = true;
            bn.BindTranslation = glm::vec3(0.0f);
            bn.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            bn.BindScale = glm::vec3(1.0f);
            bn.LocalTransform = glm::mat4(1.0f);
            rig->AddBone(bn);
        }
        rig->RebuildDerivedData();
        rig->ComputeInverseBindMatrices();

        SkeletalMeshData src;
        src.Name = "CookedTwoSlotPanel";
        src.SkeletonRef = rig;
        src.MaterialSlots = {
            { "slot_0", "RedLeft", "" },
            { "slot_1", "GreenRight", "" }
        };

        const uint32_t cols = 20u;
        const uint32_t halfCols = cols / 2u;
        const uint32_t rows = 16u;
        const uint32_t stride = cols + 1u;
        src.Vertices.reserve(static_cast<size_t>(rows + 1u) * stride);
        for (uint32_t r = 0; r <= rows; ++r) {
            const float v = static_cast<float>(r) / static_cast<float>(rows);
            const float y = -0.8f + v * 1.6f;
            for (uint32_t c = 0; c <= cols; ++c) {
                const float u = static_cast<float>(c) / static_cast<float>(cols);
                const float x = -1.2f + u * 2.4f;
                SkeletalVertex sv{};
                sv.Position = glm::vec3(x, y, 0.0f);
                sv.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                sv.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                sv.TexCoord = glm::vec2(u, v);
                sv.Color = (c <= halfCols) ? glm::vec4(0.95f, 0.1f, 0.1f, 1.0f)
                                           : glm::vec4(0.1f, 0.95f, 0.1f, 1.0f);
                if (c < halfCols) {
                    sv.AddBoneData(1, 0.7f);
                    sv.AddBoneData(2, 0.3f);
                } else {
                    const float t = static_cast<float>(c - halfCols) / static_cast<float>(cols - halfCols);
                    sv.AddBoneData(2, 1.0f - t);
                    sv.AddBoneData(5, t);
                    if (t > 0.2f) {
                        sv.AddBoneData(4, 0.25f);
                    }
                }
                sv.NormalizeWeights(0);
                src.Vertices.push_back(sv);
            }
        }

        const uint32_t sub0First = 0u;
        for (uint32_t r = 0; r < rows; ++r) {
            for (uint32_t c = 0; c < halfCols; ++c) {
                const uint32_t i0 = r * stride + c;
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = (r + 1u) * stride + c;
                const uint32_t i3 = i2 + 1u;
                src.Indices.push_back(i0); src.Indices.push_back(i1); src.Indices.push_back(i2);
                src.Indices.push_back(i1); src.Indices.push_back(i3); src.Indices.push_back(i2);
            }
        }
        const uint32_t sub0Count = static_cast<uint32_t>(src.Indices.size()) - sub0First;

        const uint32_t sub1First = static_cast<uint32_t>(src.Indices.size());
        for (uint32_t r = 0; r < rows; ++r) {
            for (uint32_t c = halfCols; c < cols; ++c) {
                const uint32_t i0 = r * stride + c;
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = (r + 1u) * stride + c;
                const uint32_t i3 = i2 + 1u;
                src.Indices.push_back(i0); src.Indices.push_back(i1); src.Indices.push_back(i2);
                src.Indices.push_back(i1); src.Indices.push_back(i3); src.Indices.push_back(i2);
            }
        }
        const uint32_t sub1Count = static_cast<uint32_t>(src.Indices.size()) - sub1First;
        src.Submeshes = {
            { sub0First, sub0Count, 0u },
            { sub1First, sub1Count, 1u }
        };
        src.ComputeJointInfluenceBounds();

        const std::string rigSig = SkeletonDefinition::ComputeSignature(rig->GetBones());
        SkeletalGeometryCookRequest cookReq;
        cookReq.LODProfile.LevelCount = 4u;
        cookReq.LODProfile.ActiveBoneCountTargets = { 0u, 4u, 3u, 2u };
        cookReq.LODProfile.MaxRelativeErrors = { 0.0f, 0.05f, 0.12f, 0.25f };
        const SHA256Digest prodKey = SHA256Hasher::ComputeString("SkinnedGPUM23B2Cook");
        std::vector<uint8_t> cookedBytes;
        std::string cookErr;
        if (SkeletalGeometryCooker::CookSkeletalMeshBinary(src, rigSig, prodKey, cookReq, true, cookedBytes, cookErr)) {
            if (AnimationAssetCodec::DecodeGeometry(cookedBytes, out.RawDecodedData, nullptr, &cookErr, rigSig)) {
                out.RawDecodedData.SkeletonRef = rig;
                out.Mesh = SkeletalMesh::Create(out.RawDecodedData, &cookErr);
            }
        }

        AnimationClipDefinition clipA;
        clipA.Id = "m23b2-poseA";
        clipA.Name = "PoseLeft";
        clipA.Duration = 1.0f;
        clipA.FrameRate = 60.0f;
        {
            AnimationChannel ch1;
            ch1.BoneName = "B1";
            ch1.Positions = { {0.0f, {-0.6f, 0.0f, 0.0f}}, {1.0f, {-0.6f, 0.0f, 0.0f}} };
            clipA.Channels.push_back(ch1);
        }

        AnimationClipDefinition clipB;
        clipB.Id = "m23b2-poseB";
        clipB.Name = "PoseRight";
        clipB.Duration = 1.0f;
        clipB.FrameRate = 60.0f;
        {
            AnimationChannel ch1;
            ch1.BoneName = "B1";
            ch1.Positions = { {0.0f, {0.6f, 0.0f, 0.0f}}, {1.0f, {0.6f, 0.0f, 0.0f}} };
            clipB.Channels.push_back(ch1);
        }

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "m23b2-ctrl";
        ctrl.Name = "M23B2Ctrl";
        ctrl.EntryStateId = "left";
        ParameterDefinition poseParam;
        poseParam.Id = "p-pose";
        poseParam.Name = "PoseRight";
        poseParam.Type = AnimatorParameterType::Bool;
        poseParam.Default = false;
        ctrl.Parameters.push_back(poseParam);
        ctrl.States = {
            { "left", "PoseLeft", AnimationNodeType::Clip, "inline:poseA", 1.0f, true },
            { "right", "PoseRight", AnimationNodeType::Clip, "inline:poseB", 1.0f, true }
        };
        TransitionDefinition toRight;
        toRight.Id = "t-right";
        toRight.FromState = "left";
        toRight.ToState = "right";
        toRight.CrossfadeSeconds = 0.0f;
        toRight.AllConditions = { { "p-pose", ConditionOperator::IsTrue, false } };
        TransitionDefinition toLeft;
        toLeft.Id = "t-left";
        toLeft.FromState = "right";
        toLeft.ToState = "left";
        toLeft.CrossfadeSeconds = 0.0f;
        toLeft.AllConditions = { { "p-pose", ConditionOperator::IsFalse, false } };
        ctrl.Transitions = { toRight, toLeft };

        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:poseA", [&]() {
                auto c = std::make_shared<AnimationClip>(clipA.Name, clipA.Duration, clipA.FrameRate);
                c->ReplaceChannels(clipA.Channels, rig.get());
                return c;
            }() },
            { "inline:poseB", [&]() {
                auto c = std::make_shared<AnimationClip>(clipB.Name, clipB.Duration, clipB.FrameRate);
                c->ReplaceChannels(clipB.Channels, rig.get());
                return c;
            }() }
        };
        out.StateMachine = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        out.Rig = std::move(rig);
        return out;
    }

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

        const std::string forwardSrc = ReadText(KITE_FORWARD_PBR_SHADER_PATH);
        SKIN_CHECK(!forwardSrc.empty(), "Loaded ForwardPBR.hlsl source");

        for (RHIShaderFormat fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
            const char* fmtName = (fmt == RHIShaderFormat::DXIL) ? "DXIL SM 6.0" : "SPIR-V";

            RHIShaderCompileDesc vsDesc;
            vsDesc.Source = forwardSrc;
            vsDesc.SourcePath = KITE_FORWARD_PBR_SHADER_PATH;
            vsDesc.EntryPoint = "VSMainSkinned";
            vsDesc.Stage = RHIShaderStage::Vertex;
            vsDesc.Format = fmt;
            vsDesc.ShaderModel = "6_0";
            vsDesc.HLSLVersion = "2021";
            vsDesc.Macros = { { "KITE_SKINNED_VERTEX", "1" } };
            vsDesc.IncludeDirs = { KITE_SHADER_DIR };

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
        diagDesc.SourcePath = std::string(KITE_SHADER_DIR) + "/SkinnedDiagTest.hlsl";
        diagDesc.EntryPoint = "VSMain";
        diagDesc.Stage = RHIShaderStage::Vertex;
        diagDesc.Format = shaderFmt;
        diagDesc.ShaderModel = "6_0";
        diagDesc.HLSLVersion = "2021";
        diagDesc.IncludeDirs = { KITE_SHADER_DIR };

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
            const std::string forwardSrc = ReadText(KITE_FORWARD_PBR_SHADER_PATH);
            RHIShaderCompileDesc fwdDesc;
            fwdDesc.Source = forwardSrc;
            fwdDesc.SourcePath = KITE_FORWARD_PBR_SHADER_PATH;
            fwdDesc.EntryPoint = "VSMainSkinned";
            fwdDesc.Stage = RHIShaderStage::Vertex;
            fwdDesc.Format = shaderFmt;
            fwdDesc.ShaderModel = "6_0";
            fwdDesc.HLSLVersion = "2021";
            fwdDesc.Macros = { { "KITE_SKINNED_VERTEX", "1" } };
            fwdDesc.IncludeDirs = { KITE_SHADER_DIR };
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

        auto PackMat3x4 = [&](const glm::mat4& m) -> RenderPackedBoneMatrix3x4 {
            RenderPackedBoneMatrix3x4 out{};
            MatrixToRows3x4(m, out.Row0, out.Row1, out.Row2);
            return out;
        };

        auto runSceneRendererSkinnedPasses = [&]() -> bool {
            JobSystem::Init(1);
            struct ScenePassGuard {
                RHISceneRenderer Renderer;
                ~ScenePassGuard() {
                    RHIDevice::Get().WaitIdle();
                    Renderer.Shutdown();
                    RHIMaterial::ReleaseDefaultTextures();
                    ScriptHotReloadManager::Get().Shutdown();
                    JobSystem::Shutdown();
                }
            } sceneGuard;
            SKIN_CHECK(sceneGuard.Renderer.Init(device, false), "RHISceneRenderer::Init succeeded for skinned pass test");
            auto& renderer = sceneGuard.Renderer;

            constexpr uint32_t kViewSize = 128;
            RHITexture colorRT, depthRT;
            SKIN_CHECK(colorRT.Init(RHITextureDesc::RenderTarget2D(kViewSize, kViewSize, RHITextureFormat::RGBA8_UNORM, "SkinnedSceneColor")) &&
                       depthRT.Init(RHITextureDesc::DepthStencil2D(kViewSize, kViewSize, RHITextureFormat::D32_FLOAT, "SkinnedSceneDepth")),
                       "Created 128x128 scene render targets");

            auto readTextureBytes = [&](RHITexture* tex, uint32_t bytesPerPixel) -> std::vector<uint8_t> {
                if (!tex || !tex->IsValid()) return {};
                const uint32_t w = tex->GetWidth();
                const uint32_t h = tex->GetHeight();
                RHIBufferDesc rbDesc;
                rbDesc.Size = static_cast<uint64_t>(w) * h * bytesPerPixel;
                rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
                RHIBuffer rb;
                RHICommandBuffer cmd;
                if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return {};
                nri::TextureDataLayoutDesc layout{};
                layout.rowPitch = w * bytesPerPixel;
                layout.slicePitch = static_cast<uint64_t>(w) * h * bytesPerPixel;
                nri::TextureRegionDesc region{};
                region.width = w;
                region.height = h;
                region.depth = 1;
                cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex->GetNative(), region);
                cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResource);
                if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
                const void* ptr = rb.Map();
                if (!ptr) return {};
                std::vector<uint8_t> bytes(rbDesc.Size);
                std::memcpy(bytes.data(), ptr, bytes.size());
                rb.Unmap();
                return bytes;
            };

            auto projectToPixel = [](const PerspectiveCamera& cam, uint32_t w, uint32_t h, const glm::vec3& wp,
                                     uint32_t& outX, uint32_t& outY) -> bool {
                const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(wp, 1.0f);
                if (clip.w <= 1e-5f) return false;
                const float ndcX = clip.x / clip.w;
                const float ndcY = clip.y / clip.w;
                const float u = ndcX * 0.5f + 0.5f;
                const float v = 0.5f - ndcY * 0.5f;
                if (u < 0.0f || u >= 1.0f || v < 0.0f || v >= 1.0f) return false;
                outX = std::min(w - 1u, static_cast<uint32_t>(u * static_cast<float>(w)));
                outY = std::min(h - 1u, static_cast<uint32_t>(v * static_cast<float>(h)));
                return true;
            };

            auto makeViewTargets = [&](const SceneRenderSettings& reqSettings) -> std::shared_ptr<RHIViewTargets> {
                const auto backendPolicy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
                const auto effective = ViewTargetContract::ResolveEffectiveSettings(
                    backendPolicy.ResolveSettings(reqSettings), false, true, nullptr);
                ViewTargetContract::ViewTargetPolicyInput ti{};
                ti.Width = kViewSize;
                ti.Height = kViewSize;
                ti.ColorFormat = RHITextureFormat::RGBA8_UNORM;
                ti.DepthFormat = RHITextureFormat::D32_FLOAT;
                ti.EnableDepth = true;
                ti.OwnPrimary = false;
                ti.IsSubCapture = false;
                ti.WantsSubsurface = false;
                const RHIViewTargetDesc desc = ViewTargetContract::BuildViewTargetDesc(effective, ti);
                auto vt = std::make_shared<RHIViewTargets>();
                if (!vt->Configure(desc, nullptr, nullptr, FroxelHistoryPolicy::AllowStaticFog)) return nullptr;
                return vt;
            };

            // Build shared 2-submesh unit quad skinned mesh (Submesh 0 -> Joint 0, Submesh 1 -> Joint 1).
            std::vector<RHISkinnedVertex3D> quadVerts;
            std::vector<uint32_t> quadIndices;
            for (uint32_t sub = 0; sub < 2u; ++sub) {
                const uint32_t base = static_cast<uint32_t>(quadVerts.size());
                const glm::vec3 pos[4] = {
                    { -0.85f, -0.85f, 0.0f },
                    {  0.85f, -0.85f, 0.0f },
                    {  0.85f,  0.85f, 0.0f },
                    { -0.85f,  0.85f, 0.0f }
                };
                const glm::vec2 uvs[4] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
                for (int c = 0; c < 4; ++c) {
                    RHISkinnedVertex3D v{};
                    v.Position = pos[c];
                    v.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                    v.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                    v.TexCoord = uvs[c];
                    v.Color = glm::vec4(1.0f);
                    v.JointIndices = glm::uvec4(sub, 0u, 0u, 0u);
                    v.JointWeights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                    quadVerts.push_back(v);
                }
                quadIndices.insert(quadIndices.end(), { base + 0u, base + 1u, base + 2u, base + 0u, base + 2u, base + 3u });
            }
            const std::vector<RHISkinnedSubmesh> quadSubmeshes = {
                { "Submesh0", "slot_0", 0u, 0u, 6u, 0u, static_cast<uint32_t>(quadVerts.size()), glm::vec3(-0.85f, -0.85f, -0.1f), glm::vec3(0.85f, 0.85f, 0.1f) },
                { "Submesh1", "slot_1", 1u, 6u, 6u, 0u, static_cast<uint32_t>(quadVerts.size()), glm::vec3(-0.85f, -0.85f, -0.1f), glm::vec3(0.85f, 0.85f, 0.1f) }
            };
            RHISkinnedMesh sharedQuadMesh;
            SKIN_CHECK(sharedQuadMesh.Init(quadVerts, quadIndices, quadSubmeshes, "SharedTwoSubmeshQuad"),
                       "Initialized 2-submesh skinned quad mesh");
            const auto sharedQuadView = sharedQuadMesh.CaptureView();
            SKIN_CHECK(sharedQuadView && sharedQuadView->IsValid() && sharedQuadView->GetSubmeshCount() == 2u,
                       "Captured 2-submesh RHISkinnedMeshView");

            // =========================================================================
            // Sub-test A: Multi-Actor Forward + MaterialGraph + Cutout + Transparent
            //             + SurfaceNormal (ScreenNormal) + Unsupported Fallback Diag
            // =========================================================================
            {
                const std::string tag = (backend == RHIType::Vulkan) ? "vk" : "dx12";
                const std::filesystem::path mgPath = std::filesystem::temp_directory_path() /
                    ("kite_skinned_mg_" + tag + ".kiteasset");
                struct TempFileRemover {
                    std::filesystem::path Path;
                    ~TempFileRemover() {
                        std::error_code ec;
                        std::filesystem::remove(Path, ec);
                    }
                } mgRemover{ mgPath };

                MaterialGraphDocument mgDoc = MaterialGraph::Create("SkinnedMGGreen");
                mgDoc.CullMode = "Back";
                MaterialGraphNode greenConst;
                greenConst.ID = 2;
                greenConst.Type = "Constant";
                greenConst.Properties.push_back({"value", MaterialValue{MaterialValueType::Float3, {0.0f, 1.0f, 0.0f}}, {}});
                greenConst.Outputs.push_back({"value", MaterialValueType::Float3, {}, {}});
                mgDoc.Nodes.push_back(std::move(greenConst));
                MaterialGraphNode roughConst;
                roughConst.ID = 3;
                roughConst.Type = "Constant";
                roughConst.Properties.push_back({"value", MaterialValue{MaterialValueType::Float, {1.0f}}, {}});
                roughConst.Outputs.push_back({"value", MaterialValueType::Float, {}, {}});
                mgDoc.Nodes.push_back(std::move(roughConst));
                mgDoc.Connections.push_back({{2, "value"}, {1, "BaseColor"}, {}});
                mgDoc.Connections.push_back({{2, "value"}, {1, "Emission"}, {}});
                mgDoc.Connections.push_back({{3, "value"}, {1, "Roughness"}, {}});
                MaterialGraphDiagnostic mgErr;
                SKIN_CHECK(MaterialGraph::Save(mgPath, mgDoc, &mgErr),
                           ("Saved temporary Material Graph asset: " + mgErr.Code + " " + mgErr.Message).c_str());

                RHIMaterialDesc redDesc;
                redDesc.Name = "SkinnedOpaqueRed";
                redDesc.SurfaceType = SurfaceType::Opaque;
                redDesc.CullMode = CullMode::Back;
                redDesc.BaseColor = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                redDesc.EmissiveColor = glm::vec3(1.0f, 0.0f, 0.0f);
                redDesc.EmissiveIntensity = 1.0f;
                redDesc.Roughness = 1.0f;
                redDesc.EnableSpecularHighlights = false;
                auto redMat = std::make_shared<RHIMaterial>(redDesc);

                auto cutoutAlpha = std::make_shared<RHITexture>();
                auto alphaTexDesc = RHITextureDesc::RenderTarget2D(16, 16, RHITextureFormat::RGBA8_UNORM, "SkinnedCutoutAlpha");
                alphaTexDesc.Usage = RHITextureUsage::ShaderResource;
                SKIN_CHECK(cutoutAlpha->Init(alphaTexDesc), "Created cutout alpha texture");
                {
                    std::vector<uint8_t> texBytes(16u * 16u * 4u, 255u);
                    for (size_t i = 0; i < 16u * 16u; ++i) {
                        if (i % 16u < 8u) texBytes[i * 4u + 3u] = 0u;
                    }
                    nri::TextureSubresourceUploadDesc sub{};
                    sub.slices = texBytes.data();
                    sub.sliceNum = 1;
                    sub.rowPitch = 16u * 4u;
                    sub.slicePitch = 16u * 16u * 4u;
                    nri::TextureUploadDesc upload{};
                    upload.texture = cutoutAlpha->GetNative();
                    upload.subresources = &sub;
                    upload.planes = nri::PlaneBits::COLOR;
                    upload.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER };
                    SKIN_CHECK(device.UploadData(&upload, 1, nullptr, 0) == nri::Result::SUCCESS,
                               "Uploaded half-discard cutout texture");
                }

                RHIMaterialDesc cutoutDesc;
                cutoutDesc.Name = "SkinnedCutoutBlue";
                cutoutDesc.SurfaceType = SurfaceType::Cutout;
                cutoutDesc.CullMode = CullMode::None;
                cutoutDesc.AlphaCutoff = 0.5f;
                cutoutDesc.BaseColor = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
                cutoutDesc.EmissiveColor = glm::vec3(0.0f, 0.0f, 1.0f);
                cutoutDesc.EmissiveIntensity = 1.0f;
                cutoutDesc.Roughness = 1.0f;
                cutoutDesc.EnableSpecularHighlights = false;
                auto cutoutMat = std::make_shared<RHIMaterial>(cutoutDesc);
                cutoutMat->SetShadingModel(RHIShadingModel::TexturedPBR);
                cutoutMat->SetTexture(RHITextureSlot::Albedo, cutoutAlpha);

                RHIMaterialDesc transDesc;
                transDesc.Name = "SkinnedTransYellow";
                transDesc.SurfaceType = SurfaceType::Transparent;
                transDesc.CullMode = CullMode::None;
                transDesc.DepthWrite = false;
                transDesc.BaseColor = glm::vec4(1.0f, 1.0f, 0.0f, 0.75f);
                transDesc.EmissiveColor = glm::vec3(1.0f, 1.0f, 0.0f);
                transDesc.EmissiveIntensity = 1.0f;
                transDesc.Roughness = 1.0f;
                transDesc.EnableSpecularHighlights = false;
                auto transMat = std::make_shared<RHIMaterial>(transDesc);

                RenderWorld world;
                world.SceneRevision = 1;
                world.DirectionalLight = RenderDirectionalLight{};
                world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.0f, 0.2f, 1.0f));
                world.DirectionalLight->CastsShadows = false;
                world.DirectionalLight->AmbientIntensity = 0.4f;

                // Actor 1: Submesh 0 = Opaque Red @ (-1.8, +1.4, 0) rotated +25 deg Y;
                //          Submesh 1 = Material Graph Green @ (+1.8, +1.4, 0)
                RenderSkinInstance actor1;
                actor1.EntityID = 101u;
                actor1.NativeView = sharedQuadView;
                actor1.WorldTransform = glm::mat4(1.0f);
                actor1.CastsShadows = false;
                actor1.Visible = true;
                actor1.HasValidBounds = true;
                actor1.WorldBoundsMin = glm::vec3(-4.0f, -4.0f, -2.0f);
                actor1.WorldBoundsMax = glm::vec3(4.0f, 4.0f, 2.0f);
                const glm::mat4 bone10 = glm::translate(glm::mat4(1.0f), glm::vec3(-1.8f, 1.4f, 0.0f)) *
                                         glm::rotate(glm::mat4(1.0f), glm::radians(25.0f), glm::vec3(0.0f, 1.0f, 0.0f));
                const glm::mat4 bone11 = glm::translate(glm::mat4(1.0f), glm::vec3(1.8f, 1.4f, 0.0f));
                actor1.CurrPalette = { PackMat3x4(bone10), PackMat3x4(bone11) };
                actor1.PrevPalette = actor1.CurrPalette;
                {
                    RenderMaterialData m0;
                    m0.RHIMaterialAsset = redMat;
                    RenderMaterialData m1;
                    m1.UseMaterialGraph = true;
                    m1.MaterialPath = mgPath.string();
                    actor1.SubmeshMaterials = { m0, m1 };
                }

                // Actor 2: Submesh 0 = Cutout Blue @ (-1.8, -1.4, 0);
                //          Submesh 1 = Transparent Yellow @ (+1.8, -1.4, 0)
                RenderSkinInstance actor2;
                actor2.EntityID = 102u;
                actor2.NativeView = sharedQuadView;
                actor2.WorldTransform = glm::mat4(1.0f);
                actor2.CastsShadows = false;
                actor2.Visible = true;
                actor2.HasValidBounds = true;
                actor2.WorldBoundsMin = glm::vec3(-4.0f, -4.0f, -2.0f);
                actor2.WorldBoundsMax = glm::vec3(4.0f, 4.0f, 2.0f);
                const glm::mat4 bone20 = glm::translate(glm::mat4(1.0f), glm::vec3(-1.8f, -1.4f, 0.0f));
                const glm::mat4 bone21 = glm::translate(glm::mat4(1.0f), glm::vec3(1.8f, -1.4f, 0.0f));
                actor2.CurrPalette = { PackMat3x4(bone20), PackMat3x4(bone21) };
                actor2.PrevPalette = actor2.CurrPalette;
                {
                    RenderMaterialData m0;
                    m0.RHIMaterialAsset = cutoutMat;
                    RenderMaterialData m1;
                    m1.RHIMaterialAsset = transMat;
                    actor2.SubmeshMaterials = { m0, m1 };
                }

                // Actor 3: Unsupported UseCustomShader without UseMaterialGraph -> SKINNING_CUSTOM_SHADER_UNSUPPORTED
                RenderSkinInstance actor3;
                actor3.EntityID = 103u;
                actor3.NativeView = sharedQuadView;
                actor3.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -6.0f)) *
                                        glm::scale(glm::mat4(1.0f), glm::vec3(0.02f));
                actor3.CastsShadows = false;
                actor3.Visible = true;
                actor3.HasValidBounds = true;
                actor3.WorldBoundsMin = glm::vec3(-0.2f, -0.2f, -6.2f);
                actor3.WorldBoundsMax = glm::vec3(0.2f, 0.2f, -5.8f);
                actor3.CurrPalette = { PackMat3x4(glm::mat4(1.0f)), PackMat3x4(glm::mat4(1.0f)) };
                actor3.PrevPalette = actor3.CurrPalette;
                {
                    RenderMaterialData customMat;
                    customMat.RHIMaterialAsset = redMat;
                    customMat.UseCustomShader = true;
                    customMat.UseMaterialGraph = false;
                    customMat.CustomShaderPath = "missing_custom_shader.hlsl";
                    RenderMaterialData fallbackOk;
                    fallbackOk.RHIMaterialAsset = redMat;
                    actor3.SubmeshMaterials = { customMat, fallbackOk };
                }

                world.Skins = { actor1, actor2, actor3 };

                PerspectiveCamera cam(45.0f, 1.0f, 0.1f, 100.0f);
                cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 10.0f),
                                                glm::vec3(0.0f, 0.0f, 0.0f),
                                                glm::vec3(0.0f, 1.0f, 0.0f)),
                                  glm::vec3(0.0f, 0.0f, 10.0f));

                SceneRenderSettings settings;
                settings.EnableSkybox = false;
                settings.EnableParticles = false;
                settings.EnableToneMapping = false;
                settings.EnableShadows = false;
                settings.EnableStudioLightLobes = false;
                settings.EnableGTAO = true; // Activates SurfaceNormal pass & ScreenNormal target.

                auto partATargets = makeViewTargets(settings);
                SKIN_CHECK(partATargets != nullptr, "Configured canonical ViewTargets for Part A ScreenNormal");
                renderer.RenderWorldView(world, cam, &colorRT, &depthRT, settings, nullptr, partATargets);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(),
                           "Part A multi-actor multi-submesh skinned RenderWorldView succeeded");

                const auto& matDiags = renderer.GetMaterialDiagnostics();
                const auto diagIt = matDiags.find(103u);
                SKIN_CHECK(diagIt != matDiags.end() &&
                           diagIt->second.find("SKINNING_CUSTOM_SHADER_UNSUPPORTED") != std::string::npos,
                           "Actor 3 UseCustomShader emitted SKINNING_CUSTOM_SHADER_UNSUPPORTED diagnostic");

                const auto colorBytes = readTextureBytes(&colorRT, 4u);
                SKIN_CHECK(colorBytes.size() == kViewSize * kViewSize * 4u, "Read back Part A color target");

                auto sampleRGB = [&](uint32_t px, uint32_t py) -> glm::ivec3 {
                    const size_t idx = (static_cast<size_t>(py) * kViewSize + px) * 4u;
                    return glm::ivec3(colorBytes[idx + 0u], colorBytes[idx + 1u], colorBytes[idx + 2u]);
                };

                uint32_t rx = 0, ry = 0, gx = 0, gy = 0, cdx = 0, cdy = 0, cbx = 0, cby = 0, yx = 0, yy = 0;
                SKIN_CHECK(projectToPixel(cam, kViewSize, kViewSize, glm::vec3(-1.8f, 1.4f, 0.0f), rx, ry) &&
                           projectToPixel(cam, kViewSize, kViewSize, glm::vec3( 1.8f, 1.4f, 0.0f), gx, gy) &&
                           projectToPixel(cam, kViewSize, kViewSize, glm::vec3(-1.8f - 0.42f, -1.4f, 0.0f), cdx, cdy) &&
                           projectToPixel(cam, kViewSize, kViewSize, glm::vec3(-1.8f + 0.42f, -1.4f, 0.0f), cbx, cby) &&
                           projectToPixel(cam, kViewSize, kViewSize, glm::vec3( 1.8f, -1.4f, 0.0f), yx, yy),
                           "Projected all Part A deformed quad sample points into viewport");

                const glm::ivec3 redPx = sampleRGB(rx, ry);
                const glm::ivec3 greenPx = sampleRGB(gx, gy);
                const glm::ivec3 cutoutDiscardedPx = sampleRGB(cdx, cdy);
                const glm::ivec3 cutoutSolidPx = sampleRGB(cbx, cby);
                const glm::ivec3 transPx = sampleRGB(yx, yy);

                std::cout << "  [SkinnedGPU Scene] PartA samples (" << (backend == RHIType::Vulkan ? "vulkan" : "d3d12")
                          << ") red=(" << redPx.r << "," << redPx.g << "," << redPx.b << ")@(" << rx << "," << ry << ")"
                          << " green=(" << greenPx.r << "," << greenPx.g << "," << greenPx.b << ")@(" << gx << "," << gy << ")"
                          << " cut0=(" << cutoutDiscardedPx.r << "," << cutoutDiscardedPx.g << "," << cutoutDiscardedPx.b << ")@(" << cdx << "," << cdy << ")"
                          << " cut1=(" << cutoutSolidPx.r << "," << cutoutSolidPx.g << "," << cutoutSolidPx.b << ")@(" << cbx << "," << cby << ")"
                          << " trans=(" << transPx.r << "," << transPx.g << "," << transPx.b << ")@(" << yx << "," << yy << ")\n";

                SKIN_CHECK(redPx.r > 150 && redPx.r > redPx.g + 70 && redPx.r > redPx.b + 70,
                           "Actor 1 Submesh 0 (Opaque Red skinned) rendered red at deformed position");
                SKIN_CHECK(greenPx.g > 150 && greenPx.g > greenPx.r + 70 && greenPx.g > greenPx.b + 70,
                           "Actor 1 Submesh 1 (Material Graph skinned) rendered green at deformed position");
                SKIN_CHECK(cutoutDiscardedPx.r < 30 && cutoutDiscardedPx.g < 30 && cutoutDiscardedPx.b < 30,
                           "Actor 2 Submesh 0 (Cutout skinned) discarded alpha=0 half");
                SKIN_CHECK(cutoutSolidPx.b > 150 && cutoutSolidPx.b > cutoutSolidPx.r + 70 && cutoutSolidPx.b > cutoutSolidPx.g + 40,
                           "Actor 2 Submesh 0 (Cutout skinned) rendered blue on alpha=1 half");
                SKIN_CHECK(transPx.r > 120 && transPx.g > 120 && transPx.r > transPx.b + 70 && transPx.g > transPx.b + 70,
                           "Actor 2 Submesh 1 (Transparent skinned) rendered yellow at deformed position");

                RHITexture* normalTex = partATargets->Get(RHIViewTarget::ScreenNormal);
                SKIN_CHECK(normalTex != nullptr && normalTex->IsValid(), "ScreenNormal target configured when EnableGTAO=true");
                const auto normalBytes = readTextureBytes(normalTex, 8u);
                SKIN_CHECK(normalBytes.size() == kViewSize * kViewSize * 8u, "Read back RGBA16_FLOAT ScreenNormal");
                const size_t nIdx = (static_cast<size_t>(ry) * kViewSize + rx) * 8u;
                uint16_t rawH[4]{};
                std::memcpy(rawH, normalBytes.data() + nIdx, sizeof(rawH));
                const glm::vec4 decodedN(glm::unpackHalf1x16(rawH[0]), glm::unpackHalf1x16(rawH[1]),
                                         glm::unpackHalf1x16(rawH[2]), glm::unpackHalf1x16(rawH[3]));
                const glm::vec3 expectedN = glm::normalize(glm::mat3(glm::rotate(glm::mat4(1.0f), glm::radians(25.0f), glm::vec3(0.0f, 1.0f, 0.0f))) *
                                                           glm::vec3(0.0f, 0.0f, 1.0f));
                const float nCos = std::clamp(glm::dot(glm::normalize(glm::vec3(decodedN)), expectedN), -1.0f, 1.0f);
                const float nDegErr = glm::degrees(std::acos(nCos));
                SKIN_CHECK(std::isfinite(decodedN.x) && std::isfinite(decodedN.y) && std::isfinite(decodedN.z) &&
                           decodedN.w > 0.5f && nDegErr < 5.0f,
                           ("ScreenNormal world normal reflects bone rotation (+25 deg Y, err=" + std::to_string(nDegErr) + " deg)").c_str());
            }

            // =========================================================================
            // Sub-test B: Deformed Skinned Shadows (Directional CSM & Local Spotlight)
            // =========================================================================
            {
                auto floorPlane = RHIMesh::CreatePlane(30.0f, 30.0f, 1u, 1u);
                SKIN_CHECK(floorPlane != nullptr, "Created shadow floor plane");
                std::vector<RHIVertex3D> cubeVertsStatic;
                std::vector<uint32_t> cubeIndices;
                RHIMesh::GenerateCube(2.0f, cubeVertsStatic, cubeIndices);
                std::vector<RHISkinnedVertex3D> cubeSkinVerts;
                cubeSkinVerts.reserve(cubeVertsStatic.size());
                for (const auto& sv : cubeVertsStatic) {
                    RHISkinnedVertex3D v{};
                    v.Position = sv.Position;
                    v.Normal = sv.Normal;
                    v.Tangent = sv.Tangent;
                    v.TexCoord = sv.TexCoord;
                    v.Color = sv.Color;
                    v.JointIndices = glm::uvec4(0u, 0u, 0u, 0u);
                    v.JointWeights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                    cubeSkinVerts.push_back(v);
                }
                const std::vector<RHISkinnedSubmesh> cubeSubmeshes = {
                    { "CubeCaster", "caster", 0u, 0u, static_cast<uint32_t>(cubeIndices.size()), 0u,
                      static_cast<uint32_t>(cubeSkinVerts.size()), glm::vec3(-1.0f), glm::vec3(1.0f) }
                };
                RHISkinnedMesh cubeSkinMesh;
                SKIN_CHECK(cubeSkinMesh.Init(cubeSkinVerts, cubeIndices, cubeSubmeshes, "SkinnedShadowCube"),
                           "Initialized skinned cube shadow caster");
                const auto cubeSkinView = cubeSkinMesh.CaptureView();

                RHIMaterialDesc floorDesc;
                floorDesc.CullMode = CullMode::None;
                floorDesc.BaseColor = glm::vec4(0.8f, 0.8f, 0.8f, 1.0f);
                floorDesc.Roughness = 0.8f;
                auto floorMat = std::make_shared<RHIMaterial>(floorDesc);

                RenderWorld swWorld;
                swWorld.SceneRevision = 10;
                RenderMeshInstance floorInst;
                floorInst.EntityID = 200u;
                floorInst.NativeView = floorPlane->CaptureView();
                floorInst.Material.RHIMaterialAsset = floorMat;
                floorInst.CastsShadows = false;
                swWorld.Meshes = { floorInst };

                RenderSkinInstance caster;
                caster.EntityID = 201u;
                caster.NativeView = cubeSkinView;
                caster.WorldTransform = glm::mat4(1.0f); // Deformation is purely via bone 0!
                caster.CastsShadows = true;
                caster.Visible = true;
                caster.HasValidBounds = true;
                caster.SubmeshMaterials = { RenderMaterialData{} };
                caster.SubmeshMaterials[0].RHIMaterialAsset = floorMat;

                PerspectiveCamera shadowCam(55.0f, 1.0f, 0.1f, 100.0f);
                shadowCam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 8.0f, 12.0f),
                                                      glm::vec3(0.0f, 0.0f, 0.0f),
                                                      glm::vec3(0.0f, 1.0f, 0.0f)),
                                        glm::vec3(0.0f, 8.0f, 12.0f));

                SceneRenderSettings shSettings;
                shSettings.EnableSkybox = false;
                shSettings.EnableParticles = false;
                shSettings.EnableToneMapping = false;
                shSettings.EnableStudioLightLobes = false;
                shSettings.LocalShadowResolution = 256u;

                auto measureDarkenedCentroidX = [&](const std::vector<uint8_t>& off,
                                                    const std::vector<uint8_t>& on,
                                                    size_t& outCount) -> float {
                    outCount = 0;
                    double sumX = 0.0;
                    for (uint32_t y = 0; y < kViewSize; ++y) {
                        for (uint32_t x = 0; x < kViewSize; ++x) {
                            const size_t i = (static_cast<size_t>(y) * kViewSize + x) * 4u;
                            const int offLum = int(off[i]) + off[i + 1u] + off[i + 2u];
                            const int onLum = int(on[i]) + on[i + 1u] + on[i + 2u];
                            if (offLum > onLum + 25) {
                                ++outCount;
                                sumX += static_cast<double>(x);
                            }
                        }
                    }
                    return outCount > 0 ? static_cast<float>(sumX / static_cast<double>(outCount)) : -1.0f;
                };

                auto setPoseX = [&](float xOffset) {
                    const glm::mat4 m = glm::translate(glm::mat4(1.0f), glm::vec3(xOffset, 1.5f, 0.0f));
                    caster.CurrPalette = { PackMat3x4(m) };
                    caster.PrevPalette = caster.CurrPalette;
                    caster.WorldBoundsMin = glm::vec3(xOffset - 1.1f, 0.4f, -1.1f);
                    caster.WorldBoundsMax = glm::vec3(xOffset + 1.1f, 2.6f, 1.1f);
                    swWorld.Skins = { caster };
                };

                // B1: Directional CSM shadow shifts from left pose (x=-2.2) to right pose (x=+2.2)
                swWorld.DirectionalLight = RenderDirectionalLight{};
                swWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.0f, 1.0f, 0.15f));
                swWorld.DirectionalLight->ShadowQuality = 0;
                swWorld.DirectionalLight->MaxShadowDistance = 40.0f;
                swWorld.DirectionalLight->CascadeSplitLambda = 0.65f;
                swWorld.DirectionalLight->ShadowSlopeBias = 0.002f;
                swWorld.DirectionalLight->ShadowNormalBias = 0.015f;

                setPoseX(-2.2f);
                shSettings.EnableShadows = false;
                renderer.RenderWorldView(swWorld, shadowCam, &colorRT, &depthRT, shSettings);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "CSM shadow-off Pose 1 failed");
                const auto csmOff1 = readTextureBytes(&colorRT, 4u);
                shSettings.EnableShadows = true;
                renderer.RenderWorldView(swWorld, shadowCam, &colorRT, &depthRT, shSettings);
                SKIN_CHECK(renderer.WasLastRenderSuccessful() && renderer.GetCascadedShadows().GetDrawCount() > 0u,
                           "CSM shadow-on Pose 1 drew skinned caster");
                const auto csmOn1 = readTextureBytes(&colorRT, 4u);

                setPoseX(+2.2f);
                shSettings.EnableShadows = false;
                renderer.RenderWorldView(swWorld, shadowCam, &colorRT, &depthRT, shSettings);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "CSM shadow-off Pose 2 failed");
                const auto csmOff2 = readTextureBytes(&colorRT, 4u);
                shSettings.EnableShadows = true;
                renderer.RenderWorldView(swWorld, shadowCam, &colorRT, &depthRT, shSettings);
                SKIN_CHECK(renderer.WasLastRenderSuccessful() && renderer.GetCascadedShadows().GetDrawCount() > 0u,
                           "CSM shadow-on Pose 2 drew skinned caster");
                const auto csmOn2 = readTextureBytes(&colorRT, 4u);

                size_t csmDark1 = 0, csmDark2 = 0;
                const float csmMeanX1 = measureDarkenedCentroidX(csmOff1, csmOn1, csmDark1);
                const float csmMeanX2 = measureDarkenedCentroidX(csmOff2, csmOn2, csmDark2);
                SKIN_CHECK(csmDark1 > 15u && csmDark2 > 15u && csmMeanX1 < 64.0f && csmMeanX2 > 64.0f && csmMeanX2 > csmMeanX1 + 10.0f,
                           "CSM skinned shadow darkened floor and shifted centroid with animated bone pose");

                // B2: Local spotlight shadow shifts from left pose (x=-2.2) to right pose (x=+2.2)
                swWorld.DirectionalLight.reset();
                RenderSpotLight spot;
                spot.EntityID = 202u;
                spot.Position = glm::vec3(0.0f, 9.0f, 0.2f);
                spot.Direction = glm::normalize(-spot.Position);
                spot.Range = 25.0f;
                spot.Intensity = 6000.0f;
                spot.InnerAngle = 35.0f;
                spot.OuterAngle = 55.0f;
                spot.Shadows.CastShadows = true;
                swWorld.SpotLights = { spot };

                setPoseX(-2.2f);
                shSettings.EnableShadows = false;
                renderer.RenderWorldView(swWorld, shadowCam, &colorRT, &depthRT, shSettings);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Local spot shadow-off Pose 1 failed");
                const auto spotOff1 = readTextureBytes(&colorRT, 4u);
                shSettings.EnableShadows = true;
                renderer.RenderWorldView(swWorld, shadowCam, &colorRT, &depthRT, shSettings);
                SKIN_CHECK(renderer.WasLastRenderSuccessful() && renderer.GetLocalShadows().GetDrawCount() > 0u,
                           "Local spot shadow-on Pose 1 drew skinned caster");
                const auto spotOn1 = readTextureBytes(&colorRT, 4u);

                setPoseX(+2.2f);
                shSettings.EnableShadows = false;
                renderer.RenderWorldView(swWorld, shadowCam, &colorRT, &depthRT, shSettings);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Local spot shadow-off Pose 2 failed");
                const auto spotOff2 = readTextureBytes(&colorRT, 4u);
                shSettings.EnableShadows = true;
                renderer.RenderWorldView(swWorld, shadowCam, &colorRT, &depthRT, shSettings);
                SKIN_CHECK(renderer.WasLastRenderSuccessful() && renderer.GetLocalShadows().GetDrawCount() > 0u,
                           "Local spot shadow-on Pose 2 drew skinned caster");
                const auto spotOn2 = readTextureBytes(&colorRT, 4u);

                size_t spotDark1 = 0, spotDark2 = 0;
                const float spotMeanX1 = measureDarkenedCentroidX(spotOff1, spotOn1, spotDark1);
                const float spotMeanX2 = measureDarkenedCentroidX(spotOff2, spotOn2, spotDark2);
                SKIN_CHECK(spotDark1 > 15u && spotDark2 > 15u && spotMeanX1 < 64.0f && spotMeanX2 > 64.0f && spotMeanX2 > spotMeanX1 + 10.0f,
                           "Local spot skinned shadow darkened floor and shifted centroid with animated bone pose");
            }

            // =========================================================================
            // Sub-test C: Two-Frame Skinned Velocity Pass (VSMeshSkinned)
            // =========================================================================
            {
                RHIMaterialDesc velMatDesc;
                velMatDesc.Name = "SkinnedVelOpaque";
                velMatDesc.SurfaceType = SurfaceType::Opaque;
                velMatDesc.CullMode = CullMode::Back;
                velMatDesc.BaseColor = glm::vec4(0.75f, 0.75f, 0.75f, 1.0f);
                auto velMat = std::make_shared<RHIMaterial>(velMatDesc);

                const glm::mat4 poseA = glm::translate(glm::mat4(1.0f), glm::vec3(-0.8f, 0.0f, 0.0f));
                const glm::mat4 poseB = glm::translate(glm::mat4(1.0f), glm::vec3(+0.2f, 0.0f, 0.0f));

                RenderWorld velWorld;
                velWorld.SceneRevision = 20;
                velWorld.DirectionalLight = RenderDirectionalLight{};
                velWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.0f, 0.2f, 1.0f));
                velWorld.DirectionalLight->CastsShadows = false;

                RenderSkinInstance velActor;
                velActor.EntityID = 301u;
                velActor.StableUUID = 30101u;
                velActor.NativeView = sharedQuadView;
                velActor.WorldTransform = glm::mat4(1.0f);
                velActor.PrevWorldTransform = glm::mat4(1.0f);
                velActor.CastsShadows = false;
                velActor.Visible = true;
                velActor.HasValidBounds = true;
                velActor.WorldBoundsMin = glm::vec3(-3.0f, -2.0f, -0.5f);
                velActor.WorldBoundsMax = glm::vec3( 3.0f,  4.5f,  0.5f);
                velActor.HasMotionHistory = false;
                velActor.CurrPalette = { PackMat3x4(poseA), PackMat3x4(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 3.0f, 0.0f))) };
                velActor.PrevPalette = velActor.CurrPalette;
                {
                    RenderMaterialData m;
                    m.RHIMaterialAsset = velMat;
                    velActor.SubmeshMaterials = { m, m };
                }
                velWorld.Skins = { velActor };

                PerspectiveCamera velCam(45.0f, 1.0f, 0.1f, 100.0f);
                velCam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 10.0f),
                                                   glm::vec3(0.0f, 0.0f, 0.0f),
                                                   glm::vec3(0.0f, 1.0f, 0.0f)),
                                     glm::vec3(0.0f, 0.0f, 10.0f));

                SceneRenderSettings velSettings;
                velSettings.EnableSkybox = false;
                velSettings.EnableParticles = false;
                velSettings.EnableToneMapping = false;
                velSettings.EnableShadows = false;
                velSettings.EnableStudioLightLobes = false;
                velSettings.EnableTAA = true;

                auto velTargets = makeViewTargets(velSettings);
                SKIN_CHECK(velTargets != nullptr, "Configured canonical ViewTargets for Part C Velocity");
                // Frame 1: seed temporal history at Pose A.
                renderer.RenderWorldView(velWorld, velCam, &colorRT, &depthRT, velSettings, nullptr, velTargets);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Velocity Frame 1 (Pose A) succeeded");

                // Frame 2: advance skeletal palette to Pose B with stationary WorldTransform.
                velWorld.Skins[0].CurrPalette[0] = PackMat3x4(poseB);
                velWorld.Skins[0].PrevPalette[0] = PackMat3x4(poseA);
                velWorld.Skins[0].HasMotionHistory = true;
                renderer.RenderWorldView(velWorld, velCam, &colorRT, &depthRT, velSettings, nullptr, velTargets);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Velocity Frame 2 (Pose B) succeeded");

                RHITexture* velTex = velTargets->GetVelocity();
                SKIN_CHECK(velTex != nullptr && velTex->IsValid(), "Velocity RG16_SFLOAT target exists with TAA enabled");
                const auto velBytes = readTextureBytes(velTex, 4u);
                SKIN_CHECK(velBytes.size() == kViewSize * kViewSize * 4u, "Read back RG16_SFLOAT Velocity target");

                uint32_t vxPx = 0, vyPx = 0;
                SKIN_CHECK(projectToPixel(velCam, kViewSize, kViewSize, glm::vec3(+0.2f, 0.0f, 0.0f), vxPx, vyPx),
                           "Projected Pose B center into viewport");
                const size_t vIdx = (static_cast<size_t>(vyPx) * kViewSize + vxPx) * 4u;
                uint16_t rawVel[2]{};
                std::memcpy(rawVel, velBytes.data() + vIdx, sizeof(rawVel));
                const float velX = glm::unpackHalf1x16(rawVel[0]);
                const float velY = glm::unpackHalf1x16(rawVel[1]);
                SKIN_CHECK(std::isfinite(velX) && std::isfinite(velY) && velX > 0.02f && std::abs(velY) < 0.02f,
                           ("VSMeshSkinned produced non-zero horizontal velocity (vx=" + std::to_string(velX) +
                            ", vy=" + std::to_string(velY) + ")").c_str());
            }

            // =========================================================================
            // Sub-test D (M19-02.7): SimulationClock Presentation Lerp,
            //                        Per-View Velocity History & ContinuityEpoch Cuts
            // =========================================================================
            {
                auto rigD = std::make_shared<Skeleton>("PartDRig");
                {
                    Bone rootBone;
                    rootBone.Name = "Root";
                    rootBone.ParentID = -1;
                    rootBone.HasExplicitBindTRS = true;
                    rootBone.LocalTransform = glm::mat4(1.0f);
                    rigD->AddBone(rootBone);

                    Bone moverBone;
                    moverBone.Name = "Mover";
                    moverBone.ParentID = 0;
                    moverBone.HasExplicitBindTRS = true;
                    moverBone.LocalTransform = glm::mat4(1.0f);
                    rigD->AddBone(moverBone);
                    rigD->ComputeInverseBindMatrices();
                }

                SkeletalMeshData meshDataD;
                meshDataD.Name = "PartDMovingQuad";
                meshDataD.SkeletonRef = rigD;
                {
                    const glm::vec3 corners[4] = {
                        { -0.85f, -0.85f, 0.0f },
                        {  0.85f, -0.85f, 0.0f },
                        {  0.85f,  0.85f, 0.0f },
                        { -0.85f,  0.85f, 0.0f }
                    };
                    const glm::vec2 uvs[4] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
                    for (int c = 0; c < 4; ++c) {
                        SkeletalVertex v;
                        v.Position = corners[c];
                        v.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                        v.TexCoord = uvs[c];
                        v.Color = glm::vec4(1.0f);
                        v.AddBoneData(1, 1.0f);
                        v.NormalizeWeights(0);
                        meshDataD.Vertices.push_back(v);
                    }
                    meshDataD.Indices = { 0u, 1u, 2u, 0u, 2u, 3u };
                    meshDataD.Submeshes = { { 0u, 6u, 0u } };
                    meshDataD.MaterialSlots = { { "slot_0", "Body", "" } };
                    meshDataD.ComputeTangents();
                    meshDataD.ComputeJointInfluenceBounds();
                }
                std::string meshDiagD;
                auto skelMeshD = SkeletalMesh::Create(meshDataD, &meshDiagD);
                SKIN_CHECK(skelMeshD != nullptr, ("Part D SkeletalMesh::Create failed: " + meshDiagD).c_str());

                AnimationClipDefinition clipDefD;
                clipDefD.Id = "partd-movex";
                clipDefD.Name = "MoveX";
                clipDefD.Duration = 2.0f;
                clipDefD.FrameRate = 60.0f;
                {
                    AnimationChannel ch;
                    ch.BoneName = "Mover";
                    ch.Positions = {
                        { 0.0f, glm::vec3(-1.2f, 0.0f, 0.0f) },
                        { 2.0f, glm::vec3(+3.6f, 0.0f, 0.0f) }
                    };
                    clipDefD.Channels.push_back(ch);
                }
                auto clipD = std::make_shared<AnimationClip>(clipDefD.Name, clipDefD.Duration, clipDefD.FrameRate);
                clipD->ReplaceChannels(clipDefD.Channels, rigD.get());

                AnimatorControllerDefinition ctrlD;
                ctrlD.Id = "partd-ctrl";
                ctrlD.Name = "PartDCtrl";
                ctrlD.EntryStateId = "s-move";
                ctrlD.States = { { "s-move", "Move", AnimationNodeType::Clip, "inline:movex", 1.0f, true } };
                std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clipsD{
                    { "inline:movex", clipD }
                };
                auto smD = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrlD, rigD, "", nullptr, &clipsD);
                SKIN_CHECK(smD != nullptr, "Compiled Part D moving state machine");
                auto animatorD = std::make_shared<Animator>(rigD);
                animatorD->SetStateMachine(smD);

                auto sceneD = std::make_shared<Scene>();
                auto actorD = sceneD->CreateEntity("PartDActor");
                actorD.AddComponent<SkeletalMeshComponent>(skelMeshD);
                auto& acD = actorD.AddComponent<AnimatorComponent>(animatorD);

                SimulationClock simClock(0.10f, 0.25f);
                const uint32_t simSteps = simClock.Advance(0.20f + 0.025f);
                SKIN_CHECK(simSteps == 2u && std::abs(simClock.GetInterpolationAlpha() - 0.25f) < 1e-4f,
                           "SimulationClock produced 2 fixed ticks and alpha=0.25 remainder");
                sceneD->OnRuntimeStart(nullptr);
                sceneD->ExecuteFixedTick(Timestep(0.25f), nullptr); // t=0.25 => x=-0.60
                sceneD->ExecuteFixedTick(Timestep(0.25f), nullptr); // t=0.50 => x=0.00 (Prev=-0.60, Curr=0.00)

                RHIMaterialDesc velMatDescD;
                velMatDescD.Name = "PartDOpaque";
                velMatDescD.SurfaceType = SurfaceType::Opaque;
                velMatDescD.CullMode = CullMode::None;
                velMatDescD.BaseColor = glm::vec4(0.8f, 0.8f, 0.8f, 1.0f);
                auto velMatD = std::make_shared<RHIMaterial>(velMatDescD);

                auto extractResolvedD = [&](float alpha) -> RenderWorld {
                    sceneD->SetPresentationAlpha(alpha);
                    RenderWorld w = ExtractRenderWorld(*sceneD);
                    if (!w.Skins.empty() && !w.Skins[0].SubmeshMaterials.empty()) {
                        w.Skins[0].SubmeshMaterials[0].RHIMaterialAsset = velMatD;
                    }
                    ResolveRenderWorldResources(w);
                    return w;
                };

                const uint64_t tickIndexBeforeExtract = acD.CurrTickIndex;
                const AnimatorStateSnapshot snapBeforeExtract = acD.AnimatorInstance->CaptureDebugSnapshot();
                const RenderWorld w025 = extractResolvedD(0.25f);
                const RenderWorld w075 = extractResolvedD(0.75f);
                SKIN_CHECK(w025.Skins.size() == 1u && w075.Skins.size() == 1u &&
                           w025.ViewSceneRevision.has_value() && w075.ViewSceneRevision.has_value() &&
                           *w025.ViewSceneRevision == *w075.ViewSceneRevision &&
                           w025.ViewSceneRevision.value() == sceneD->GetSceneGeneration(),
                           "ViewSceneRevision stays invariant across presentation samples");
                SKIN_CHECK(acD.CurrTickIndex == tickIndexBeforeExtract &&
                           std::abs(acD.AnimatorInstance->CaptureDebugSnapshot().StateTimeSeconds - snapBeforeExtract.StateTimeSeconds) < 1e-6f,
                           "Presentation extraction leaves simulation clocks untouched");
                const float interpX025 = w025.Skins[0].CurrPalette[1].Row0.w;
                const float interpX075 = w075.Skins[0].CurrPalette[1].Row0.w;
                SKIN_CHECK(std::abs(interpX025 - (-0.45f)) < 1e-3f && std::abs(interpX075 - (-0.15f)) < 1e-3f,
                           ("SimulationClock presentation lerp interpolated exact sub-tick bone positions (0.25->" +
                            std::to_string(interpX025) + ", 0.75->" + std::to_string(interpX075) + ")").c_str());

                PerspectiveCamera cam0(45.0f, 1.0f, 0.1f, 100.0f);
                cam0.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 10.0f),
                                                 glm::vec3(0.0f, 0.0f, 0.0f),
                                                 glm::vec3(0.0f, 1.0f, 0.0f)),
                                   glm::vec3(0.0f, 0.0f, 10.0f));
                PerspectiveCamera cam1(45.0f, 1.0f, 0.1f, 100.0f);
                cam1.SetViewMatrix(glm::lookAtRH(glm::vec3(0.5f, 0.0f, 10.0f),
                                                 glm::vec3(0.5f, 0.0f, 0.0f),
                                                 glm::vec3(0.0f, 1.0f, 0.0f)),
                                   glm::vec3(0.5f, 0.0f, 10.0f));

                SceneRenderSettings velSettingsD;
                velSettingsD.EnableSkybox = false;
                velSettingsD.EnableParticles = false;
                velSettingsD.EnableToneMapping = false;
                velSettingsD.EnableShadows = false;
                velSettingsD.EnableStudioLightLobes = false;
                velSettingsD.EnableTAA = true;

                auto targetsA = makeViewTargets(velSettingsD);
                auto targetsB = makeViewTargets(velSettingsD);
                RHITexture colorRTB, depthRTB;
                SKIN_CHECK(targetsA != nullptr && targetsB != nullptr &&
                           colorRTB.Init(RHITextureDesc::RenderTarget2D(kViewSize, kViewSize, RHITextureFormat::RGBA8_UNORM, "PartDColorB")) &&
                           depthRTB.Init(RHITextureDesc::DepthStencil2D(kViewSize, kViewSize, RHITextureFormat::D32_FLOAT, "PartDDepthB")),
                           "Created independent View A and View B targets");

                auto computeExpectedVelPx = [&](const PerspectiveCamera& currCam, const PerspectiveCamera& prevCam,
                                                const glm::vec3& currPt, const glm::vec3& prevPt,
                                                float& outExpVxPx, float& outExpVyPx) {
                    auto clipToUV = [](const glm::vec4& clip) -> glm::vec2 {
                        const glm::vec2 ndc = glm::vec2(clip.x, clip.y) / std::max(std::abs(clip.w), 1e-6f);
                        return glm::vec2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
                    };
                    const glm::vec2 currUV = clipToUV(currCam.GetViewProjectionMatrixZO() * glm::vec4(currPt, 1.0f));
                    const glm::vec2 prevUV = clipToUV(prevCam.GetViewProjectionMatrixZO() * glm::vec4(prevPt, 1.0f));
                    const glm::vec2 deltaUV = currUV - prevUV;
                    outExpVxPx = deltaUV.x * static_cast<float>(kViewSize);
                    outExpVyPx = deltaUV.y * static_cast<float>(kViewSize);
                };

                auto measureVelPx = [&](RHITexture* velTex, const PerspectiveCamera& cam, const glm::vec3& worldPt,
                                        float& outVxPx, float& outVyPx) -> bool {
                    const auto velBytes = readTextureBytes(velTex, 4u);
                    if (velBytes.size() != kViewSize * kViewSize * 4u) return false;
                    uint32_t px = 0, py = 0;
                    if (!projectToPixel(cam, kViewSize, kViewSize, worldPt, px, py)) return false;
                    const size_t idx = (static_cast<size_t>(py) * kViewSize + px) * 4u;
                    uint16_t rawVel[2]{};
                    std::memcpy(rawVel, velBytes.data() + idx, sizeof(rawVel));
                    const float vx = glm::unpackHalf1x16(rawVel[0]);
                    const float vy = glm::unpackHalf1x16(rawVel[1]);
                    if (!std::isfinite(vx) || !std::isfinite(vy)) return false;
                    outVxPx = vx * static_cast<float>(kViewSize);
                    outVyPx = vy * static_cast<float>(kViewSize);
                    return true;
                };

                // 1) Moving bones + static camera (View A: alpha=0.25 -> alpha=0.75)
                renderer.RenderWorldView(w025, cam0, &colorRT, &depthRT, velSettingsD, nullptr, targetsA, false, RenderViewKind::Main);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Part D View A frame 1 (alpha=0.25) succeeded");
                renderer.RenderWorldView(w075, cam0, &colorRT, &depthRT, velSettingsD, nullptr, targetsA, false, RenderViewKind::Main);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Part D View A frame 2 (alpha=0.75) succeeded");
                {
                    float mvx = 0.0f, mvy = 0.0f, evx = 0.0f, evy = 0.0f;
                    computeExpectedVelPx(cam0, cam0, glm::vec3(-0.15f, 0.0f, 0.0f), glm::vec3(-0.45f, 0.0f, 0.0f), evx, evy);
                    SKIN_CHECK(measureVelPx(targetsA->GetVelocity(), cam0, glm::vec3(-0.15f, 0.0f, 0.0f), mvx, mvy) &&
                               evx > 2.0f && std::abs(mvx - evx) <= 0.25f && std::abs(mvy - evy) <= 0.25f,
                               ("Part D moving-bone velocity within 0.25 px (measured=(" + std::to_string(mvx) + "," + std::to_string(mvy) +
                                ") expected=(" + std::to_string(evx) + "," + std::to_string(evy) + "))").c_str());
                }

                // 2) Skipped tick (static presentation pose at alpha=0.75 + static camera)
                renderer.RenderWorldView(w075, cam0, &colorRT, &depthRT, velSettingsD, nullptr, targetsA, false, RenderViewKind::Main);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Part D View A frame 3 (skipped tick) succeeded");
                {
                    float mvx = 0.0f, mvy = 0.0f;
                    SKIN_CHECK(measureVelPx(targetsA->GetVelocity(), cam0, glm::vec3(-0.15f, 0.0f, 0.0f), mvx, mvy) &&
                               std::abs(mvx) <= 0.25f && std::abs(mvy) <= 0.25f,
                               ("Part D skipped-tick zero velocity within 0.25 px (measured=(" +
                                std::to_string(mvx) + "," + std::to_string(mvy) + "))").c_str());
                }

                // 3) Static pose (alpha=0.75) + moving camera (cam0 -> cam1)
                renderer.RenderWorldView(w075, cam1, &colorRT, &depthRT, velSettingsD, nullptr, targetsA, false, RenderViewKind::Main);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Part D View A frame 4 (moving camera) succeeded");
                {
                    float mvx = 0.0f, mvy = 0.0f, evx = 0.0f, evy = 0.0f;
                    computeExpectedVelPx(cam1, cam0, glm::vec3(-0.15f, 0.0f, 0.0f), glm::vec3(-0.15f, 0.0f, 0.0f), evx, evy);
                    SKIN_CHECK(measureVelPx(targetsA->GetVelocity(), cam1, glm::vec3(-0.15f, 0.0f, 0.0f), mvx, mvy) &&
                               std::abs(evx) > 2.0f && std::abs(mvx - evx) <= 0.25f && std::abs(mvy - evy) <= 0.25f,
                               ("Part D static-pose moving-camera velocity within 0.25 px (measured=(" + std::to_string(mvx) + "," + std::to_string(mvy) +
                                ") expected=(" + std::to_string(evx) + "," + std::to_string(evy) + "))").c_str());
                }

                // 4) Independent views (View B remains isolated while View A advances through alpha=0.50 and alpha=0.75)
                const RenderWorld w050 = extractResolvedD(0.50f);
                renderer.RenderWorldView(w025, cam0, &colorRTB, &depthRTB, velSettingsD, nullptr, targetsB, false, RenderViewKind::AssetPreview);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Part D View B frame 1 (alpha=0.25) succeeded");
                renderer.RenderWorldView(w050, cam0, &colorRT, &depthRT, velSettingsD, nullptr, targetsA, false, RenderViewKind::Main);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Part D View A intermediate (alpha=0.50) succeeded");
                renderer.RenderWorldView(w075, cam0, &colorRT, &depthRT, velSettingsD, nullptr, targetsA, false, RenderViewKind::Main);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Part D View A intermediate (alpha=0.75) succeeded");
                renderer.RenderWorldView(w075, cam0, &colorRTB, &depthRTB, velSettingsD, nullptr, targetsB, false, RenderViewKind::AssetPreview);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Part D View B frame 2 (alpha=0.75) succeeded");
                {
                    float mvx = 0.0f, mvy = 0.0f, evx = 0.0f, evy = 0.0f;
                    computeExpectedVelPx(cam0, cam0, glm::vec3(-0.15f, 0.0f, 0.0f), glm::vec3(-0.45f, 0.0f, 0.0f), evx, evy);
                    SKIN_CHECK(measureVelPx(targetsB->GetVelocity(), cam0, glm::vec3(-0.15f, 0.0f, 0.0f), mvx, mvy) &&
                               std::abs(mvx - evx) <= 0.25f && std::abs(mvy - evy) <= 0.25f,
                               ("Part D independent View B velocity preserved (measured=(" + std::to_string(mvx) + "," + std::to_string(mvy) +
                                ") expected=(" + std::to_string(evx) + "," + std::to_string(evy) + "))").c_str());
                }

                // 5) 1-frame ContinuityEpoch cut invalidation & smooth recovery on View A
                acD.NotifyContinuityCut();
                sceneD->ExecuteFixedTick(Timestep(0.25f), nullptr); // t=0.75 => x=+0.60
                const RenderWorld wCut = extractResolvedD(1.0f);
                SKIN_CHECK(std::abs(wCut.Skins[0].CurrPalette[1].Row0.w - (+0.60f)) < 1e-3f,
                           "Part D post-cut pose reached x=+0.60");
                renderer.RenderWorldView(wCut, cam0, &colorRT, &depthRT, velSettingsD, nullptr, targetsA, false, RenderViewKind::Main);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Part D View A ContinuityEpoch cut frame succeeded");
                {
                    float mvx = 0.0f, mvy = 0.0f;
                    SKIN_CHECK(measureVelPx(targetsA->GetVelocity(), cam0, glm::vec3(+0.60f, 0.0f, 0.0f), mvx, mvy) &&
                               std::abs(mvx) <= 0.01f && std::abs(mvy) <= 0.01f,
                               ("Part D ContinuityEpoch invalidated 1 frame of skin motion history cleanly (measured=(" +
                                std::to_string(mvx) + "," + std::to_string(mvy) + "))").c_str());
                }

                sceneD->ExecuteFixedTick(Timestep(0.25f), nullptr); // t=1.00 => x=+1.20, same ContinuityEpoch
                const RenderWorld wRecover = extractResolvedD(1.0f);
                renderer.RenderWorldView(wRecover, cam0, &colorRT, &depthRT, velSettingsD, nullptr, targetsA, false, RenderViewKind::Main);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Part D View A post-cut recovery frame succeeded");
                {
                    float mvx = 0.0f, mvy = 0.0f, evx = 0.0f, evy = 0.0f;
                    computeExpectedVelPx(cam0, cam0, glm::vec3(+1.20f, 0.0f, 0.0f), glm::vec3(+0.60f, 0.0f, 0.0f), evx, evy);
                    SKIN_CHECK(measureVelPx(targetsA->GetVelocity(), cam0, glm::vec3(+1.20f, 0.0f, 0.0f), mvx, mvy) &&
                               evx > 2.0f && std::abs(mvx - evx) <= 0.25f && std::abs(mvy - evy) <= 0.25f,
                               ("Part D recovered accurate velocity on frame after ContinuityEpoch cut (measured=(" +
                                std::to_string(mvx) + "," + std::to_string(mvy) + ") expected=(" +
                                std::to_string(evx) + "," + std::to_string(evy) + "))").c_str());
                }
            }

            // =========================================================================
            // Sub-test E (M19-02.8): RenderWorld RHIObjectPicker (Deformed Skin,
            //                        Cutout Hole, Overlapping Skins, Stale Rejection,
            //                        and Animation Clock Purity)
            // =========================================================================
            {
                const std::string tagE = (backend == RHIType::Vulkan) ? "vk" : "dx12";
                const std::filesystem::path cutoutTgaPath = std::filesystem::temp_directory_path() /
                    ("kite_pick_cutout_" + tagE + ".tga");
                struct TgaRemover {
                    std::filesystem::path Path;
                    ~TgaRemover() {
                        std::error_code ec;
                        std::filesystem::remove(Path, ec);
                    }
                } tgaRemover{ cutoutTgaPath };

                {
                    std::vector<uint8_t> tgaBytes(18u + 16u * 16u * 4u, 0u);
                    tgaBytes[2] = 2u;   // uncompressed true-color
                    tgaBytes[12] = 16u; // width = 16
                    tgaBytes[14] = 16u; // height = 16
                    tgaBytes[16] = 32u; // 32 bpp BGRA
                    tgaBytes[17] = 0x28u;
                    for (size_t y = 0; y < 16u; ++y) {
                        for (size_t x = 0; x < 16u; ++x) {
                            const size_t dst = 18u + (y * 16u + x) * 4u;
                            tgaBytes[dst + 0u] = 255u;
                            tgaBytes[dst + 1u] = 255u;
                            tgaBytes[dst + 2u] = 255u;
                            tgaBytes[dst + 3u] = (x < 8u) ? 0u : 255u;
                        }
                    }
                    std::ofstream tgaOut(cutoutTgaPath, std::ios::binary | std::ios::trunc);
                    tgaOut.write(reinterpret_cast<const char*>(tgaBytes.data()),
                                 static_cast<std::streamsize>(tgaBytes.size()));
                    SKIN_CHECK(tgaOut.good(), "Wrote temporary half-cutout TGA texture for picking");
                }

                auto rigE = std::make_shared<Skeleton>("PartERig");
                {
                    Bone rootBone;
                    rootBone.Name = "Root";
                    rootBone.ParentID = -1;
                    rootBone.HasExplicitBindTRS = true;
                    rootBone.LocalTransform = glm::mat4(1.0f);
                    rigE->AddBone(rootBone);

                    Bone bone1;
                    bone1.Name = "Shift";
                    bone1.ParentID = 0;
                    bone1.HasExplicitBindTRS = true;
                    bone1.LocalTransform = glm::mat4(1.0f);
                    rigE->AddBone(bone1);
                    rigE->ComputeInverseBindMatrices();
                }

                SkeletalMeshData meshDataE;
                meshDataE.Name = "PartEBindLeftQuad";
                meshDataE.SkeletonRef = rigE;
                {
                    // Bind pose sits at x in [-2.85, -1.15]; animation shifts bone 1 by +2.5 -> posed x in [-0.35, +1.35]
                    const glm::vec3 corners[4] = {
                        { -2.85f, -0.85f, 0.0f },
                        { -1.15f, -0.85f, 0.0f },
                        { -1.15f,  0.85f, 0.0f },
                        { -2.85f,  0.85f, 0.0f }
                    };
                    const glm::vec2 uvs[4] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
                    for (int c = 0; c < 4; ++c) {
                        SkeletalVertex v;
                        v.Position = corners[c];
                        v.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                        v.TexCoord = uvs[c];
                        v.Color = glm::vec4(1.0f);
                        v.AddBoneData(1, 1.0f);
                        v.NormalizeWeights(0);
                        meshDataE.Vertices.push_back(v);
                    }
                    meshDataE.Indices = { 0u, 1u, 2u, 0u, 2u, 3u };
                    meshDataE.Submeshes = { { 0u, 6u, 0u } };
                    meshDataE.MaterialSlots = { { "slot_0", "Quad", "" } };
                    meshDataE.ComputeTangents();
                    meshDataE.ComputeJointInfluenceBounds();
                }
                std::string meshDiagE;
                auto skelMeshE = SkeletalMesh::Create(meshDataE, &meshDiagE);
                SKIN_CHECK(skelMeshE != nullptr, ("Part E SkeletalMesh::Create failed: " + meshDiagE).c_str());

                AnimationClipDefinition clipShiftDef;
                clipShiftDef.Id = "parte-shift";
                clipShiftDef.Name = "ShiftRight";
                clipShiftDef.Duration = 1.0f;
                {
                    AnimationChannel ch;
                    ch.BoneName = "Shift";
                    ch.Positions = {
                        { 0.0f, glm::vec3(+2.5f, 0.0f, 0.0f) },
                        { 1.0f, glm::vec3(+2.5f, 0.0f, 0.0f) }
                    };
                    clipShiftDef.Channels.push_back(ch);
                }
                auto clipShift = std::make_shared<AnimationClip>(clipShiftDef.Name, clipShiftDef.Duration, 60.0f);
                clipShift->ReplaceChannels(clipShiftDef.Channels, rigE.get());

                AnimatorControllerDefinition ctrlE;
                ctrlE.Id = "parte-ctrl";
                ctrlE.Name = "PartECtrl";
                ctrlE.EntryStateId = "s-shift";
                ctrlE.States = { { "s-shift", "Shift", AnimationNodeType::Clip, "inline:shift", 1.0f, true } };
                std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clipsE{
                    { "inline:shift", clipShift }
                };
                auto smE = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrlE, rigE, "", nullptr, &clipsE);
                SKIN_CHECK(smE != nullptr, "Compiled Part E shift controller");

                auto pickScene = std::make_shared<Scene>();

                // 1) Static cube behind Front's old bind pose spot (-2.0, 0, -1.0)
                Entity staticCube = pickScene->CreateEntity("StaticCube");
                staticCube.GetComponent<TransformComponent>().Translation = glm::vec3(-2.0f, 0.0f, -1.0f);
                auto& cubeMesh = staticCube.AddComponent<MeshInstance3D>();
                cubeMesh.RHIMeshAsset = RHIMeshRegistry::Get().GetCube();

                // 2) Front skinned actor: bind [-2.85, -1.15] -> posed [-0.35, +1.35] with half-cutout texture
                Entity frontActor = pickScene->CreateEntity("FrontCutoutActor");
                frontActor.AddComponent<SkeletalMeshComponent>(skelMeshE);
                auto frontAnim = std::make_shared<Animator>(rigE);
                frontAnim->SetStateMachine(smE);
                auto& frontAc = frontActor.AddComponent<AnimatorComponent>(frontAnim);
                auto& frontMat = frontActor.AddComponent<MaterialComponent>();
                frontMat.SurfaceType = SurfaceType::Cutout;
                frontMat.CullMode = CullMode::None;
                frontMat.AlphaCutoff = 0.5f;
                frontMat.AlbedoColor = glm::vec4(1.0f);
                {
                    const auto u8Path = cutoutTgaPath.generic_u8string();
                    frontMat.AlbedoPath.assign(reinterpret_cast<const char*>(u8Path.data()), u8Path.size());
                }
                frontMat.UseAlbedoMap = true;
                frontMat.SyncToRHI();

                // 3) Back skinned actor: posed at [-0.35, +1.35], z = -1.5 directly behind Front's posed silhouette
                Entity backActor = pickScene->CreateEntity("BackOpaqueActor");
                backActor.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, -1.5f);
                backActor.AddComponent<SkeletalMeshComponent>(skelMeshE);
                auto backAnim = std::make_shared<Animator>(rigE);
                backAnim->SetStateMachine(smE);
                backActor.AddComponent<AnimatorComponent>(backAnim);
                auto& backMat = backActor.AddComponent<MaterialComponent>();
                backMat.SurfaceType = SurfaceType::Opaque;
                backMat.CullMode = CullMode::None;
                backMat.AlbedoColor = glm::vec4(0.0f, 1.0f, 0.0f, 1.0f);
                backMat.SyncToRHI();

                pickScene->OnRuntimeStart(nullptr);
                pickScene->ExecuteFixedTick(Timestep(0.25f), nullptr);
                pickScene->SetPresentationAlpha(1.0f);

                PerspectiveCamera pickCam(45.0f, 1.0f, 0.1f, 100.0f);
                pickCam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 10.0f),
                                                    glm::vec3(0.0f, 0.0f, 0.0f),
                                                    glm::vec3(0.0f, 1.0f, 0.0f)),
                                      glm::vec3(0.0f, 0.0f, 10.0f));

                SceneRenderSettings pickSettings;
                pickSettings.EnableSkybox = false;
                pickSettings.EnableParticles = false;
                pickSettings.EnableToneMapping = false;
                pickSettings.EnableShadows = false;
                pickSettings.EnableStudioLightLobes = false;

                RenderWorld presentedPickWorld = ExtractRenderWorld(*pickScene);
                SKIN_CHECK(ResolveRenderWorldResources(presentedPickWorld),
                           "Resolved native RenderWorld resources for Part E picking");
                renderer.RenderWorldView(presentedPickWorld, pickCam, &colorRT, &depthRT,
                                         pickSettings, nullptr, nullptr, false, RenderViewKind::Main);
                SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Rendered presented Main frame for Part E picking");

                const uint64_t tickBeforePick = frontAc.CurrTickIndex;
                const AnimatorStateSnapshot snapBeforePick = frontAc.AnimatorInstance->CaptureDebugSnapshot();
                const glm::vec3 bone1BeforePick = frontAc.CurrTickPose.Transforms[1].Translation;

                uint32_t oldBindX = 0, oldBindY = 0;
                uint32_t frontOpaqueX = 0, frontOpaqueY = 0;
                uint32_t frontHoleX = 0, frontHoleY = 0;
                uint32_t skyX = 0, skyY = 0;
                SKIN_CHECK(projectToPixel(pickCam, kViewSize, kViewSize, glm::vec3(-2.0f, 0.0f, -0.5f), oldBindX, oldBindY) &&
                           projectToPixel(pickCam, kViewSize, kViewSize, glm::vec3(+0.9f, 0.0f, 0.0f), frontOpaqueX, frontOpaqueY) &&
                           projectToPixel(pickCam, kViewSize, kViewSize, glm::vec3(+0.1f, 0.0f, 0.0f), frontHoleX, frontHoleY) &&
                           projectToPixel(pickCam, kViewSize, kViewSize, glm::vec3(0.0f, +3.2f, 0.0f), skyX, skyY),
                           "Projected Part E picking sample points");

                const uint32_t cubeID = static_cast<uint32_t>(static_cast<entt::entity>(staticCube));
                const uint32_t frontID = static_cast<uint32_t>(static_cast<entt::entity>(frontActor));
                const uint32_t backID = static_cast<uint32_t>(static_cast<entt::entity>(backActor));
                const UUID frontUUID = frontActor.GetUUID();

                const uint32_t hitBindSpot = renderer.PickEntity(pickScene, pickCam, kViewSize, kViewSize, oldBindX, oldBindY);
                const uint32_t hitFrontOpaque = renderer.PickEntity(pickScene, pickCam, kViewSize, kViewSize, frontOpaqueX, frontOpaqueY);
                const uint32_t hitThroughHole = renderer.PickEntity(pickScene, pickCam, kViewSize, kViewSize, frontHoleX, frontHoleY);
                const uint32_t hitEmpty = renderer.PickEntity(pickScene, pickCam, kViewSize, kViewSize, skyX, skyY);

                SKIN_CHECK(hitBindSpot == cubeID,
                           ("Old bind-pose coordinate hit StaticCube (" + std::to_string(hitBindSpot) +
                            " == " + std::to_string(cubeID) + ") instead of shifted skinned mesh").c_str());
                SKIN_CHECK(hitFrontOpaque == frontID,
                           ("Posed opaque half hit FrontCutoutActor (" + std::to_string(hitFrontOpaque) +
                            " == " + std::to_string(frontID) + ")").c_str());
                SKIN_CHECK(hitThroughHole == backID,
                           ("Cutout alpha=0 hole discarded Front and hit BackOpaqueActor (" + std::to_string(hitThroughHole) +
                            " == " + std::to_string(backID) + ")").c_str());
                SKIN_CHECK(hitEmpty == RHIObjectPicker::InvalidEntityID,
                           "Empty sky pixel returned InvalidEntityID");

                const AnimatorStateSnapshot snapAfterPick = frontAc.AnimatorInstance->CaptureDebugSnapshot();
                const glm::vec3 bone1AfterPick = frontAc.CurrTickPose.Transforms[1].Translation;
                SKIN_CHECK(frontAc.CurrTickIndex == tickBeforePick &&
                           std::abs(snapAfterPick.StateTimeSeconds - snapBeforePick.StateTimeSeconds) < 1e-6f &&
                           std::abs(snapAfterPick.NormalizedPhase - snapBeforePick.NormalizedPhase) < 1e-6f &&
                           glm::length(bone1AfterPick - bone1BeforePick) < 1e-6f,
                           "GPU picking did not advance or mutate animation clocks/poses");

                // Stale readback validation (resize, scene rev/instance/lifetime, reused/destroyed ID)
                RHIObjectPicker* picker = renderer.GetObjectPicker();
                SKIN_CHECK(picker != nullptr, "Retrieved RHIObjectPicker for stale-readback checks");
                SKIN_CHECK(renderer.PickEntity(presentedPickWorld, pickCam, kViewSize, kViewSize, frontOpaqueX, frontOpaqueY) == frontID,
                           "Direct PickEntity(RenderWorld) matched FrontCutoutActor");
                SKIN_CHECK(renderer.PickEntity(pickScene, pickCam, kViewSize, kViewSize, frontOpaqueX, frontOpaqueY) == frontID,
                           "Scene pick populated picking buffer cleanly for validation");

                const ObjectPickContext validCtx = picker->GetLastPickContext();
                const ObjectPickResult validRead = picker->ReadPixelValidated(
                    frontOpaqueX, frontOpaqueY, validCtx, &presentedPickWorld.EntityToStableUUID);
                SKIN_CHECK(validRead.Valid && validRead.EntityID == frontID && validRead.StableUUID == frontUUID,
                           "ReadPixelValidated succeeded on matching extent, scene context, and live UUID");

                {
                    ObjectPickContext badResize = validCtx;
                    badResize.Width += 16u;
                    const ObjectPickResult r = picker->ReadPixelValidated(
                        frontOpaqueX, frontOpaqueY, badResize, &presentedPickWorld.EntityToStableUUID);
                    SKIN_CHECK(!r.Valid && r.EntityID == RHIObjectPicker::InvalidEntityID,
                               "ReadPixelValidated rejected stale resize context");
                }
                {
                    ObjectPickContext badRev = validCtx;
                    badRev.SceneRevision += 1u;
                    const ObjectPickResult r = picker->ReadPixelValidated(
                        frontOpaqueX, frontOpaqueY, badRev, &presentedPickWorld.EntityToStableUUID);
                    SKIN_CHECK(!r.Valid && r.EntityID == RHIObjectPicker::InvalidEntityID,
                               "ReadPixelValidated rejected stale SceneRevision");
                }
                {
                    ObjectPickContext badInst = validCtx;
                    badInst.SceneInstanceID += 1u;
                    const ObjectPickResult r1 = picker->ReadPixelValidated(
                        frontOpaqueX, frontOpaqueY, badInst, &presentedPickWorld.EntityToStableUUID);
                    ObjectPickContext badLife = validCtx;
                    badLife.SceneLifetimeEpoch += 1u;
                    const ObjectPickResult r2 = picker->ReadPixelValidated(
                        frontOpaqueX, frontOpaqueY, badLife, &presentedPickWorld.EntityToStableUUID);
                    SKIN_CHECK(!r1.Valid && !r2.Valid,
                               "ReadPixelValidated rejected mismatched SceneInstanceID and SceneLifetimeEpoch");
                }
                {
                    auto reusedMap = presentedPickWorld.EntityToStableUUID;
                    reusedMap[frontID] = UUID(static_cast<uint64_t>(frontUUID) + 99999ull);
                    const ObjectPickResult rReused = picker->ReadPixelValidated(
                        frontOpaqueX, frontOpaqueY, validCtx, &reusedMap);
                    reusedMap.erase(frontID);
                    const ObjectPickResult rDestroyed = picker->ReadPixelValidated(
                        frontOpaqueX, frontOpaqueY, validCtx, &reusedMap);
                    SKIN_CHECK(!rReused.Valid && rReused.EntityID == RHIObjectPicker::InvalidEntityID &&
                               !rDestroyed.Valid && rDestroyed.EntityID == RHIObjectPicker::InvalidEntityID,
                               "ReadPixelValidated rejected destroyed and reused EntityID with mismatched UUID");
                }
                {
                    pickScene->DestroyEntity(frontActor);
                    const uint32_t postDestroyHit = renderer.PickEntity(pickScene, pickCam, kViewSize, kViewSize, frontOpaqueX, frontOpaqueY);
                    SKIN_CHECK(postDestroyHit == backID,
                               ("Picking after destroying FrontCutoutActor hits BackOpaqueActor (" +
                                std::to_string(postDestroyHit) + " == " + std::to_string(backID) + ")").c_str());

                    picker->Resize(kViewSize + 16u, kViewSize + 16u);
                    SKIN_CHECK(picker->ReadPixel(frontOpaqueX, frontOpaqueY) == RHIObjectPicker::InvalidEntityID,
                               "Physical Resize invalidated previous rendered picking readback");
                }
            }

            // =========================================================================
            // Sub-test F (M19-02.9): Reflection/Planar Skin Filtering, Frozen Probe
            //                        Pose Generation & Deferred-M16-RT / DDGI Diagnostics
            // =========================================================================
            {
                std::vector<RHIVertex3D> cubeVertsStatic;
                std::vector<uint32_t> cubeIndicesF;
                RHIMesh::GenerateCube(2.0f, cubeVertsStatic, cubeIndicesF);
                std::vector<RHISkinnedVertex3D> cubeSkinVerts;
                cubeSkinVerts.reserve(cubeVertsStatic.size());
                for (const auto& sv : cubeVertsStatic) {
                    RHISkinnedVertex3D v{};
                    v.Position = sv.Position;
                    v.Normal = sv.Normal;
                    v.Tangent = sv.Tangent;
                    v.TexCoord = sv.TexCoord;
                    v.Color = sv.Color;
                    v.JointIndices = glm::uvec4(0u, 0u, 0u, 0u);
                    v.JointWeights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                    cubeSkinVerts.push_back(v);
                }
                const std::vector<RHISkinnedSubmesh> cubeSubmeshes = {
                    { "Cube", "slot_0", 0u, 0u, static_cast<uint32_t>(cubeIndicesF.size()), 0u,
                      static_cast<uint32_t>(cubeSkinVerts.size()), glm::vec3(-1.0f), glm::vec3(1.0f) }
                };
                RHISkinnedMesh cubeSkinMesh;
                SKIN_CHECK(cubeSkinMesh.Init(cubeSkinVerts, cubeIndicesF, cubeSubmeshes, "SubtestFCube"),
                           "Sub-test F initialized skinned cube mesh");
                const auto cubeView = cubeSkinMesh.CaptureView();

                auto makeEmissiveMat = [&](const glm::vec3& rgb, SurfaceType surf = SurfaceType::Opaque) {
                    RHIMaterialDesc desc;
                    desc.SurfaceType = surf;
                    desc.CullMode = CullMode::None;
                    desc.BaseColor = glm::vec4(rgb, surf == SurfaceType::Transparent ? 0.8f : 1.0f);
                    desc.EmissiveColor = rgb;
                    desc.EmissiveIntensity = 4.0f;
                    return std::make_shared<RHIMaterial>(desc);
                };
                auto redEmissiveMat = makeEmissiveMat(glm::vec3(1.0f, 0.0f, 0.0f), SurfaceType::Opaque);
                auto greenEmissiveMat = makeEmissiveMat(glm::vec3(0.0f, 1.0f, 0.0f), SurfaceType::Opaque);
                auto blueTranspMat = makeEmissiveMat(glm::vec3(0.0f, 0.0f, 1.0f), SurfaceType::Transparent);

                auto readFaceCenterRGBA16F = [&](RHITexture* tex, uint32_t face, float& outR, float& outG, float& outB) -> bool {
                    if (!tex || !tex->IsValid()) return false;
                    const uint32_t w = tex->GetWidth();
                    const uint32_t h = tex->GetHeight();
                    RHIBufferDesc rbDesc;
                    rbDesc.Size = static_cast<uint64_t>(w) * h * 8u;
                    rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
                    RHIBuffer rb;
                    RHICommandBuffer cmd;
                    if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
                    nri::TextureDataLayoutDesc layout{};
                    layout.rowPitch = w * 8u;
                    layout.slicePitch = static_cast<uint64_t>(w) * h * 8u;
                    nri::TextureRegionDesc region{};
                    region.width = w;
                    region.height = h;
                    region.depth = 1;
                    region.layerOffset = static_cast<nri::Dim_t>(face);
                    cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex->GetNative(), region);
                    cmd.TransitionTexture(tex->GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResource);
                    if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
                    const void* ptr = rb.Map();
                    if (!ptr) return false;
                    std::vector<uint8_t> bytes(rbDesc.Size);
                    std::memcpy(bytes.data(), ptr, bytes.size());
                    rb.Unmap();
                    const size_t cx = w / 2u;
                    const size_t cy = h / 2u;
                    const size_t off = (cy * w + cx) * 8u;
                    uint16_t rawHalf[4]{};
                    std::memcpy(rawHalf, bytes.data() + off, sizeof(rawHalf));
                    outR = glm::unpackHalf1x16(rawHalf[0]);
                    outG = glm::unpackHalf1x16(rawHalf[1]);
                    outB = glm::unpackHalf1x16(rawHalf[2]);
                    return std::isfinite(outR) && std::isfinite(outG) && std::isfinite(outB);
                };

                // F1: Reflection probe skin exclusion & surface-mask filtering
                {
                    RenderWorld capWorld;
                    capWorld.SceneInstanceID = 90001ull;
                    capWorld.SceneLifetimeEpoch = 1ull;
                    capWorld.SceneRevision = 1ull;

                    auto makePosedCubeSkin = [&](uint32_t id, const glm::vec3& pos, const std::shared_ptr<RHIMaterial>& mat) {
                        RenderSkinInstance s;
                        s.EntityID = id;
                        s.StableUUID = UUID(id);
                        s.NativeView = cubeView;
                        s.WorldTransform = glm::mat4(1.0f);
                        s.CurrPalette = { PackMat3x4(glm::translate(glm::mat4(1.0f), pos)) };
                        s.PrevPalette = s.CurrPalette;
                        s.WorldBoundsMin = pos - glm::vec3(1.1f);
                        s.WorldBoundsMax = pos + glm::vec3(1.1f);
                        s.HasValidBounds = true;
                        s.CastsShadows = false;
                        s.Visible = true;
                        s.SubmeshMaterials = { RenderMaterialData{} };
                        s.SubmeshMaterials[0].RHIMaterialAsset = mat;
                        return s;
                    };

                    // Excluded red at (+1.9,0,0), transparent blue at (+2.4,0,0), included green at (+3.2,0,0)
                    capWorld.Skins.push_back(makePosedCubeSkin(9001u, glm::vec3(+1.9f, 0.0f, 0.0f), redEmissiveMat));
                    capWorld.Skins.push_back(makePosedCubeSkin(9003u, glm::vec3(+2.4f, 0.0f, 0.0f), blueTranspMat));
                    capWorld.Skins.push_back(makePosedCubeSkin(9002u, glm::vec3(+3.2f, 0.0f, 0.0f), greenEmissiveMat));

                    RenderReflectionProbe probe;
                    probe.EntityID = 9000u;
                    probe.StableUUID = UUID(9000ull);
                    probe.Position = glm::vec3(0.0f);
                    probe.DynamicCapture = true;
                    probe.CaptureResolution = 64u;
                    probe.CaptureShadows = false;

                    ReflectionCaptureContract::ReflectionCapturePolicy policy;
                    policy.Resolution = 64u;
                    policy.IncludeOpaqueAndCutout = true;
                    policy.IncludeTransparent = false;
                    policy.IncludeSkybox = false;
                    policy.ExcludeEntityID = 9000u;
                    policy.AdditionalExcludedEntityIDs = { 9001u };

                    SceneRenderSettings capSettings;
                    capSettings.EnableShadows = false;
                    capSettings.EnableSkybox = false;
                    capSettings.EnableParticles = false;

                    const auto capRes = renderer.CaptureDynamicReflectionProbe(capWorld, probe, capSettings, &policy);
                    SKIN_CHECK(capRes.Success && capRes.CapturedFaces == ReflectionCaptureContract::FaceCount,
                               "Sub-test F1 CaptureDynamicReflectionProbe succeeded");
                    const auto gen = renderer.GetDynamicReflectionProbe(probe);
                    SKIN_CHECK(gen && gen->RawCubemap && gen->RawCubemap->IsValid(),
                               "Sub-test F1 published RawCubemap");
                    float r = 0.0f, g = 0.0f, b = 0.0f;
                    SKIN_CHECK(readFaceCenterRGBA16F(gen->RawCubemap.get(), 0u, r, g, b) &&
                               g > 0.5f && r < 0.2f && b < 0.2f,
                               ("Sub-test F1 filtered excluded red & transparent blue skins, leaving included green (r=" +
                                std::to_string(r) + ",g=" + std::to_string(g) + ",b=" + std::to_string(b) + ")").c_str());

                    // F1b: Planar reflection skin filtering (excludes 9001, includes deformed 9004 green cube)
                    RenderWorld planarWorld;
                    planarWorld.SceneInstanceID = 90002ull;
                    planarWorld.SceneLifetimeEpoch = 1ull;
                    planarWorld.SceneRevision = 1ull;
                    planarWorld.Skins.push_back(makePosedCubeSkin(9001u, glm::vec3(0.0f, +1.5f, -3.0f), redEmissiveMat));
                    planarWorld.Skins.push_back(makePosedCubeSkin(9004u, glm::vec3(0.0f, +1.5f, -3.5f), greenEmissiveMat));

                    RenderPlanarReflector reflector;
                    reflector.EntityID = 9050u;
                    reflector.StableUUID = UUID(9050ull);
                    reflector.Position = glm::vec3(0.0f, 0.0f, 0.0f);
                    reflector.Normal = glm::vec3(0.0f, 1.0f, 0.0f);
                    reflector.HalfExtents = glm::vec2(8.0f, 8.0f);
                    reflector.CaptureShadows = false;
                    reflector.CaptureSkybox = false;

                    RHITexture planarColor, planarDepth;
                    SKIN_CHECK(planarColor.Init(RHITextureDesc::RenderTarget2D(64u, 64u, RHITextureFormat::RGBA16_FLOAT, "PlanarSkinColor")) &&
                               planarDepth.Init(RHITextureDesc::DepthStencil2D(64u, 64u, RHITextureFormat::D32_FLOAT, "PlanarSkinDepth")),
                               "Created planar reflection capture targets");
                    PlanarReflectionContract::PlanarReflectionPolicy planarPol;
                    planarPol.IncludeOpaqueAndCutout = true;
                    planarPol.IncludeTransparent = false;
                    planarPol.IncludeSkybox = false;
                    planarPol.IncludeShadows = false;
                    planarPol.ExcludeEntityID = 9050u;
                    planarPol.AdditionalExcludedEntityIDs = { 9001u };
                    PerspectiveCamera planarMainCam(55.0f, 1.0f, 0.1f, 100.0f);
                    planarMainCam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 1.8f, 3.0f),
                                                            glm::vec3(0.0f, 0.2f, -3.0f),
                                                            glm::vec3(0.0f, 1.0f, 0.0f)),
                                                glm::vec3(0.0f, 1.8f, 3.0f));
                    const auto planarRes = renderer.CapturePlanarReflection(
                        planarWorld, planarMainCam, reflector, &planarColor, &planarDepth, capSettings, &planarPol);
                    SKIN_CHECK(planarRes.Success, "Sub-test F1b CapturePlanarReflection succeeded");
                    const auto planarBytes = readTextureBytes(&planarColor, 8u);
                    SKIN_CHECK(planarBytes.size() == 64u * 64u * 8u, "Read planar RGBA16F pixels");
                    uint32_t planarGreenPx = 0u, planarRedPx = 0u;
                    for (size_t px = 0; px < 64u * 64u; ++px) {
                        uint16_t h4[4]{};
                        std::memcpy(h4, planarBytes.data() + px * 8u, sizeof(h4));
                        const float pr = glm::unpackHalf1x16(h4[0]);
                        const float pg = glm::unpackHalf1x16(h4[1]);
                        if (pg > 0.5f && pr < 0.2f) ++planarGreenPx;
                        if (pr > 0.5f && pg < 0.2f) ++planarRedPx;
                    }
                    SKIN_CHECK(planarGreenPx >= 8u && planarRedPx == 0u,
                               ("Sub-test F1b planar capture reflected deformed green skin & excluded red skin (green=" +
                                std::to_string(planarGreenPx) + ", red=" + std::to_string(planarRedPx) + ")").c_str());
                }

                // F2: Staggered 3-frame probe capture holds 1 frozen pose generation across 6 cubemap faces
                {
                    renderer.ClearDynamicReflectionProbes();
                    auto floorStatic = RHIMesh::CreatePlane(10.0f, 10.0f, 1u, 1u);
                    SKIN_CHECK(floorStatic != nullptr, "Created static anchor mesh for probe test");
                    RHIMaterialDesc darkMatDesc;
                    darkMatDesc.BaseColor = glm::vec4(0.05f, 0.05f, 0.05f, 1.0f);
                    auto darkMat = std::make_shared<RHIMaterial>(darkMatDesc);

                    RenderReflectionProbe dynProbe;
                    dynProbe.EntityID = 9020u;
                    dynProbe.StableUUID = UUID(9020ull);
                    dynProbe.Position = glm::vec3(0.0f);
                    dynProbe.DynamicCapture = true;
                    dynProbe.CaptureResolution = 32u;
                    dynProbe.CaptureShadows = false;
                    dynProbe.CaptureMode = ReflectionProbeCaptureMode::Automatic;

                    RenderWorld stagWorld;
                    stagWorld.SceneInstanceID = 777001ull;
                    stagWorld.SceneLifetimeEpoch = 1ull;
                    stagWorld.SceneRevision = 1ull;
                    stagWorld.ViewSceneRevision = 1ull;
                    RenderMeshInstance anchorMesh;
                    anchorMesh.EntityID = 9099u;
                    anchorMesh.StableUUID = UUID(9099ull);
                    anchorMesh.NativeView = floorStatic->CaptureView();
                    anchorMesh.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -15.0f, 0.0f));
                    anchorMesh.Material.RHIMaterialAsset = darkMat;
                    stagWorld.Meshes = { anchorMesh };
                    stagWorld.ReflectionProbes = { dynProbe };

                    RenderSkinInstance moverSkin;
                    moverSkin.EntityID = 9010u;
                    moverSkin.StableUUID = UUID(9010ull);
                    moverSkin.NativeView = cubeView;
                    moverSkin.Visible = true;
                    moverSkin.CastsShadows = false;
                    moverSkin.HasValidBounds = true;
                    moverSkin.SubmeshMaterials = { RenderMaterialData{} };
                    moverSkin.SubmeshMaterials[0].RHIMaterialAsset = redEmissiveMat;
                    stagWorld.Skins = { moverSkin };

                    SceneRenderSettings stagSettings;
                    stagSettings.EnableShadows = false;
                    stagSettings.EnableSkybox = false;
                    stagSettings.EnableParticles = false;
                    stagSettings.EnableToneMapping = false;
                    stagSettings.EnableTAA = false;
                    stagSettings.ReflectionCaptureMaxProbesPerFrame = 1u;
                    stagSettings.ReflectionCaptureMaxFacesPerFrame = 2u;

                    PerspectiveCamera mainCamF2(55.0f, 1.0f, 0.1f, 100.0f);
                    mainCamF2.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 8.0f),
                                                          glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                            glm::vec3(0.0f, 0.0f, 8.0f));
                    auto vtF2 = makeViewTargets(stagSettings);
                    SKIN_CHECK(vtF2 != nullptr, "Created F2 ViewTargets");

                    const glm::vec3 posePerFrame[3] = {
                        glm::vec3(+2.5f, 0.0f, 0.0f), // Frame 1 (+X, face 0)
                        glm::vec3(0.0f, +2.5f, 0.0f), // Frame 2 (+Y, face 2)
                        glm::vec3(0.0f, 0.0f, +2.5f)  // Frame 3 (+Z, face 4)
                    };
                    renderer.RequestDynamicReflectionCapture(dynProbe);
                    for (int frameIdx = 0; frameIdx < 3; ++frameIdx) {
                        const glm::vec3 p = posePerFrame[frameIdx];
                        stagWorld.Skins[0].CurrPalette = { PackMat3x4(glm::translate(glm::mat4(1.0f), p)) };
                        stagWorld.Skins[0].PrevPalette = stagWorld.Skins[0].CurrPalette;
                        stagWorld.Skins[0].WorldBoundsMin = p - glm::vec3(1.1f);
                        stagWorld.Skins[0].WorldBoundsMax = p + glm::vec3(1.1f);

                        renderer.RenderWorldView(stagWorld, mainCamF2, &colorRT, &depthRT, stagSettings, nullptr, vtF2, frameIdx == 0);
                        SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Sub-test F2 staggered Main frame succeeded");
                        const auto st = renderer.GetDynamicReflectionProbeStatus(dynProbe);
                        SKIN_CHECK(st.has_value(), "Sub-test F2 status available");
                        if (frameIdx < 2) {
                            SKIN_CHECK(st->Pending && st->CompletedFaces == static_cast<uint32_t>((frameIdx + 1) * 2),
                                       "Sub-test F2 advanced 2 cubemap faces/frame without restarting on pose updates");
                        } else {
                            SKIN_CHECK(!st->Pending && st->State == DynamicCaptureLifecycleState::Ready &&
                                       st->CompletedFaces == ReflectionCaptureContract::FaceCount,
                                       "Sub-test F2 completed all 6 cubemap faces on frame 3");
                        }
                    }

                    const auto finalGen = renderer.GetDynamicReflectionProbe(dynProbe);
                    SKIN_CHECK(finalGen && finalGen->RawCubemap && finalGen->RawCubemap->IsValid(),
                               "Sub-test F2 published staggered probe cubemap");
                    float r0 = 0, g0 = 0, b0 = 0, r2 = 0, g2 = 0, b2 = 0, r4 = 0, g4 = 0, b4 = 0;
                    SKIN_CHECK(readFaceCenterRGBA16F(finalGen->RawCubemap.get(), 0u, r0, g0, b0) &&
                               readFaceCenterRGBA16F(finalGen->RawCubemap.get(), 2u, r2, g2, b2) &&
                               readFaceCenterRGBA16F(finalGen->RawCubemap.get(), 4u, r4, g4, b4) &&
                               r0 > 0.5f && r2 < 0.1f && r4 < 0.1f,
                               ("Sub-test F2 held one frozen pose generation across all 6 faces (f0=+X red=" +
                                std::to_string(r0) + ", f2=+Y red=" + std::to_string(r2) +
                                ", f4=+Z red=" + std::to_string(r4) + ")").c_str());
                    renderer.ClearDynamicReflectionProbes();
                }

                // F3: DDGI + Deferred M16 RT omission diagnostics + ComputePreDeformedVB fallback
                {
                    RenderDDGIProbeGrid ddgiGrid{};
                    ddgiGrid.Enabled = true;
                    ddgiGrid.GridDimensions = glm::ivec3(4, 2, 4);
                    ddgiGrid.GridOrigin = glm::vec3(-3.0f, -1.0f, -3.0f);
                    ddgiGrid.GridSpacing = glm::vec3(2.0f, 2.0f, 2.0f);
                    ddgiGrid.UpdateFraction = 0.25f;
                    ddgiGrid.MaxProbesPerFrame = 8;

                    SceneRenderSettings ddgiSettings;
                    ddgiSettings.EnableDDGI = true;
                    ddgiSettings.EnableShadows = false;
                    ddgiSettings.EnableSkybox = false;
                    ddgiSettings.EnableParticles = false;
                    ddgiSettings.EnableToneMapping = false;
                    ddgiSettings.EnableTAA = false;

                    RenderWorld ddgiWorld;
                    ddgiWorld.SceneInstanceID = 888001ull;
                    ddgiWorld.SceneLifetimeEpoch = 1ull;
                    ddgiWorld.SceneRevision = 1ull;
                    ddgiWorld.ViewSceneRevision = 1ull;
                    ddgiWorld.DDGIProbeGrid = ddgiGrid;
                    RenderSkinInstance ddgiSkin;
                    ddgiSkin.EntityID = 9100u;
                    ddgiSkin.StableUUID = UUID(9100ull);
                    ddgiSkin.NativeView = cubeView;
                    ddgiSkin.CurrPalette = { RenderPackedBoneMatrix3x4{} };
                    ddgiSkin.PrevPalette = ddgiSkin.CurrPalette;
                    ddgiSkin.WorldBoundsMin = glm::vec3(-1.1f);
                    ddgiSkin.WorldBoundsMax = glm::vec3(1.1f);
                    ddgiSkin.HasValidBounds = true;
                    ddgiSkin.Visible = true;
                    ddgiSkin.RoutePolicy = SkinningRoutePolicy::VertexShader;
                    ddgiSkin.SubmeshMaterials = { RenderMaterialData{} };
                    ddgiSkin.SubmeshMaterials[0].RHIMaterialAsset = redEmissiveMat;
                    ddgiWorld.Skins = { ddgiSkin };

                    const auto backendPolicy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
                    const auto effDDGI = ViewTargetContract::ResolveEffectiveSettings(
                        backendPolicy.ResolveSettings(ddgiSettings), false, true, nullptr);
                    ViewTargetContract::ViewTargetPolicyInput tiDDGI{};
                    tiDDGI.Width = kViewSize;
                    tiDDGI.Height = kViewSize;
                    tiDDGI.ColorFormat = RHITextureFormat::RGBA8_UNORM;
                    tiDDGI.DepthFormat = RHITextureFormat::D32_FLOAT;
                    tiDDGI.EnableDepth = true;
                    tiDDGI.OwnPrimary = false;
                    tiDDGI.IsSubCapture = false;
                    tiDDGI.WantsSubsurface = false;
                    tiDDGI.DDGIProbeGrid = &*ddgiWorld.DDGIProbeGrid;
                    auto vtDDGI = std::make_shared<RHIViewTargets>();
                    SKIN_CHECK(vtDDGI->Configure(ViewTargetContract::BuildViewTargetDesc(effDDGI, tiDDGI), nullptr, nullptr,
                                                 FroxelHistoryPolicy::AllowStaticFog),
                               "Configured DDGI ViewTargets for skinned diagnostics test");

                    PerspectiveCamera ddgiCam(55.0f, 1.0f, 0.1f, 100.0f);
                    ddgiCam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 4.0f),
                                                        glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                          glm::vec3(0.0f, 0.0f, 4.0f));
                    renderer.RenderWorldView(ddgiWorld, ddgiCam, &colorRT, &depthRT, ddgiSettings, nullptr, vtDDGI, true);
                    SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Sub-test F3 DDGI + skinned render succeeded");
                    const auto rtActive = renderer.GetDiagnostics().GetFrame().SkinningRT;
                    SKIN_CHECK(rtActive.TotalVisibleSkins == 1u &&
                               rtActive.VertexShaderSkinnedCount == 1u &&
                               rtActive.DeferredRTOmittedCount == 1u &&
                               rtActive.SkinnedDrawCount >= 1u &&
                               rtActive.PaletteUsedJoints > 0u &&
                               rtActive.PaletteCapacityJoints >= rtActive.PaletteUsedJoints &&
                               rtActive.OmissionReason.find("M16_RT_DEFERRED_VS_SKINNING_OMITTED") != std::string::npos &&
                               rtActive.DDGICapturePolicy.find("DDGI_SKINNED_RASTER_CAPTURE_ACTIVE") != std::string::npos,
                               "Sub-test F3 published SkinningRT omission diagnostics and active DDGI capture policy");

                    // Now check DDGI inactive + ComputePreDeformedVB route fallback diagnostic
                    ddgiSettings.EnableDDGI = false;
                    ddgiWorld.DDGIProbeGrid.reset();
                    ddgiWorld.Skins[0].RoutePolicy = SkinningRoutePolicy::ComputePreDeformedVB;
                    auto vtNoDDGI = makeViewTargets(ddgiSettings);
                    renderer.RenderWorldView(ddgiWorld, ddgiCam, &colorRT, &depthRT, ddgiSettings, nullptr, vtNoDDGI, true);
                    SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Sub-test F3 ComputePreDeformedVB seam fallback succeeded");
                    const auto& frameDiag = renderer.GetDiagnostics().GetFrame();
                    const bool hasComputeFallback = std::any_of(
                        frameDiag.Fallbacks.begin(), frameDiag.Fallbacks.end(),
                        [](const std::string& f) { return f.find("SKINNING_COMPUTE_ROUTE_FALLBACK") != std::string::npos; });
                    SKIN_CHECK(frameDiag.SkinningRT.ComputePreDeformedCount == 1u &&
                               frameDiag.SkinningRT.DDGICapturePolicy.find("DDGI_INACTIVE") != std::string::npos &&
                               hasComputeFallback,
                               "Sub-test F3 reported ComputePreDeformedVB fallback & DDGI_INACTIVE policy");
                }
            }

            // =========================================================================
            // Sub-test G (M19-02.10 Parts 1-3): Palette Pressure, Invalid Packets,
            //                                   Preview Resize/Replace & RenderService Native
            // =========================================================================
            {
                auto makeSolidMatG = [&](const glm::vec3& rgb) {
                    RHIMaterialDesc md;
                    md.SurfaceType = SurfaceType::Opaque;
                    md.CullMode = CullMode::None;
                    md.BaseColor = glm::vec4(rgb, 1.0f);
                    md.EmissiveColor = rgb;
                    md.EmissiveIntensity = 1.0f;
                    return std::make_shared<RHIMaterial>(md);
                };
                auto redMatG = makeSolidMatG(glm::vec3(1.0f, 0.0f, 0.0f));
                auto greenMatG = makeSolidMatG(glm::vec3(0.0f, 1.0f, 0.0f));
                auto blueMatG = makeSolidMatG(glm::vec3(0.0f, 0.0f, 1.0f));

                auto makeBaseSkinG = [&](uint32_t id, const std::shared_ptr<RHIMaterial>& mat0, const std::shared_ptr<RHIMaterial>& mat1) {
                    RenderSkinInstance s;
                    s.EntityID = id;
                    s.StableUUID = UUID(id);
                    s.NativeView = sharedQuadView;
                    s.Visible = true;
                    s.CastsShadows = false;
                    s.HasValidBounds = true;
                    s.WorldBoundsMin = glm::vec3(-3.0f, -2.0f, -1.0f);
                    s.WorldBoundsMax = glm::vec3(+3.0f, +2.0f, +1.0f);
                    RenderMaterialData m0, m1;
                    m0.RHIMaterialAsset = mat0;
                    m1.RHIMaterialAsset = mat1;
                    s.SubmeshMaterials = { m0, m1 };
                    return s;
                };

                // G1: Palette pressure (24 actors x 256 joints = 6,144 joints) + 3 invalid packets
                {
                    RenderWorld stressWorld;
                    stressWorld.SceneRevision = 500ull;
                    stressWorld.ViewSceneRevision = 500ull;

                    for (uint32_t a = 0; a < 24u; ++a) {
                        RenderSkinInstance s = makeBaseSkinG(9200u + a, redMatG, redMatG);
                        s.CurrPalette.assign(256u, RenderPackedBoneMatrix3x4{});
                        if (a == 0u) {
                            s.CurrPalette[0] = PackMat3x4(glm::translate(glm::mat4(1.0f), glm::vec3(-1.5f, 0.0f, 0.0f)));
                            s.CurrPalette[1] = PackMat3x4(glm::translate(glm::mat4(1.0f), glm::vec3(+1.5f, 0.0f, 0.0f)));
                        }
                        s.PrevPalette = s.CurrPalette;
                        stressWorld.Skins.push_back(std::move(s));
                    }
                    // Invalid 1: >1024 joints (1025)
                    {
                        RenderSkinInstance bad1025 = stressWorld.Skins[0];
                        bad1025.EntityID = 9301u;
                        bad1025.CurrPalette.assign(1025u, RenderPackedBoneMatrix3x4{});
                        bad1025.PrevPalette = bad1025.CurrPalette;
                        stressWorld.Skins.push_back(std::move(bad1025));
                    }
                    // Invalid 2: empty CurrPalette
                    {
                        RenderSkinInstance badEmpty = stressWorld.Skins[0];
                        badEmpty.EntityID = 9302u;
                        badEmpty.CurrPalette.clear();
                        badEmpty.PrevPalette.clear();
                        stressWorld.Skins.push_back(std::move(badEmpty));
                    }
                    // Invalid 3: null NativeView
                    {
                        RenderSkinInstance badNull = stressWorld.Skins[0];
                        badNull.EntityID = 9303u;
                        badNull.NativeView.reset();
                        stressWorld.Skins.push_back(std::move(badNull));
                    }

                    PerspectiveCamera stressCam(55.0f, 1.0f, 0.1f, 100.0f);
                    stressCam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 5.0f),
                                                          glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                            glm::vec3(0.0f, 0.0f, 5.0f));
                    SceneRenderSettings stressSettings;
                    stressSettings.EnableShadows = false;
                    stressSettings.EnableSkybox = false;
                    stressSettings.EnableParticles = false;
                    stressSettings.EnableToneMapping = false;
                    stressSettings.EnableTAA = false;
                    auto vtStress = makeViewTargets(stressSettings);

                    renderer.RenderWorldView(stressWorld, stressCam, &colorRT, &depthRT, stressSettings, nullptr, vtStress, true);
                    SKIN_CHECK(renderer.WasLastRenderSuccessful() &&
                               renderer.GetDiagnostics().GetFrame().SkinningRT.PaletteCapacityJoints >= 6144u,
                               "Sub-test G1 survived >6K-joint palette growth and 3 invalid packets without error");
                }

                // G2: AssetPreview resize (128x128 -> 192x160) & mid-flight asset replacement
                {
                    RHISkinnedMesh altMesh;
                    SKIN_CHECK(altMesh.Init(quadVerts, quadIndices, quadSubmeshes, "AltSwapQuad"),
                               "Sub-test G2 initialized replacement RHISkinnedMesh");
                    RHITexture prevColorA, prevDepthA, prevColorB, prevDepthB;
                    SKIN_CHECK(prevColorA.Init(RHITextureDesc::RenderTarget2D(128u, 128u, RHITextureFormat::RGBA8_UNORM, "PrevColA")) &&
                               prevDepthA.Init(RHITextureDesc::DepthStencil2D(128u, 128u, RHITextureFormat::D32_FLOAT, "PrevDepA")) &&
                               prevColorB.Init(RHITextureDesc::RenderTarget2D(192u, 160u, RHITextureFormat::RGBA8_UNORM, "PrevColB")) &&
                               prevDepthB.Init(RHITextureDesc::DepthStencil2D(192u, 160u, RHITextureFormat::D32_FLOAT, "PrevDepB")),
                               "Sub-test G2 created initial and resized AssetPreview targets");

                    RenderWorld prevWorld;
                    prevWorld.SceneInstanceID = 666001ull;
                    prevWorld.SceneLifetimeEpoch = 1ull;
                    prevWorld.SceneRevision = 1ull;
                    prevWorld.Skins.push_back(makeBaseSkinG(9401u, redMatG, redMatG));
                    prevWorld.Skins[0].CurrPalette = {
                        PackMat3x4(glm::translate(glm::mat4(1.0f), glm::vec3(-1.5f, 0.0f, 0.0f))),
                        PackMat3x4(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.0f)))
                    };
                    prevWorld.Skins[0].PrevPalette = prevWorld.Skins[0].CurrPalette;

                    SceneRenderSettings prevSettings;
                    prevSettings.EnableShadows = false;
                    prevSettings.EnableSkybox = false;
                    prevSettings.EnableParticles = false;
                    prevSettings.EnableToneMapping = false;
                    prevSettings.EnableTAA = false;
                    PerspectiveCamera prevCam(55.0f, 1.0f, 0.1f, 100.0f);
                    prevCam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 4.0f),
                                                        glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                          glm::vec3(0.0f, 0.0f, 4.0f));

                    renderer.RenderWorldView(prevWorld, prevCam, &prevColorA, &prevDepthA, prevSettings, nullptr, nullptr, true, RenderViewKind::AssetPreview);
                    SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Sub-test G2 initial AssetPreview render succeeded");

                    // Resize & swap mesh/material mid-flight across overlapping frames
                    prevWorld.SceneRevision = 2ull;
                    prevWorld.Skins[0].NativeView = altMesh.CaptureView();
                    prevWorld.Skins[0].SubmeshMaterials[0].RHIMaterialAsset = blueMatG;
                    prevWorld.Skins[0].SubmeshMaterials[1].RHIMaterialAsset = blueMatG;
                    prevCam.SetPerspective(55.0f, 192.0f / 160.0f, 0.1f, 100.0f);
                    for (int f = 0; f < 4; ++f) {
                        renderer.RenderWorldView(prevWorld, prevCam, &prevColorB, &prevDepthB, prevSettings, nullptr, nullptr, f == 0, RenderViewKind::AssetPreview);
                        SKIN_CHECK(renderer.WasLastRenderSuccessful(), "Sub-test G2 resized AssetPreview frame succeeded");
                    }
                    const auto prevPx = readTextureBytes(&prevColorB, 4u);
                    const size_t midIdx = (80u * 192u + 96u) * 4u;
                    SKIN_CHECK(prevPx.size() == 192u * 160u * 4u &&
                               prevPx[midIdx + 2u] > 180u && prevPx[midIdx + 0u] < 40u,
                               "Sub-test G2 resized AssetPreview rendered swapped blue skinned mesh at center");
                }

                // G3: RenderService::Get() executes native skins cleanly with zero legacy error/fallback
                {
                    auto& rs = RenderService::Get();
                    SKIN_CHECK(rs.Init(), "Sub-test G3 RenderService::Init succeeded on active native device");
                    const auto activeCaps = rs.GetActiveCapabilities();
                    SKIN_CHECK(activeCaps.SupportsGPUSkinning,
                               "Sub-test G3 RenderService reports SupportsGPUSkinning == true");

                    RenderWorld rsWorld;
                    rsWorld.SceneInstanceID = 555001ull;
                    rsWorld.SceneLifetimeEpoch = 1ull;
                    rsWorld.SceneRevision = 1ull;
                    rsWorld.DirectionalLight = RenderDirectionalLight{};
                    rsWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.2f, 0.5f, 1.0f));
                    rsWorld.DirectionalLight->Intensity = 3.0f;
                    rsWorld.DirectionalLight->CastsShadows = false;
                    rsWorld.Skins.push_back(makeBaseSkinG(9501u, greenMatG, blueMatG));
                    rsWorld.Skins[0].CurrPalette = {
                        PackMat3x4(glm::translate(glm::mat4(1.0f), glm::vec3(-2.0f, 0.0f, 0.0f))),
                        PackMat3x4(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.0f)))
                    };
                    rsWorld.Skins[0].PrevPalette = rsWorld.Skins[0].CurrPalette;

                    ViewRequest rsReq;
                    rsReq.Kind = RenderViewKind::Main;
                    rsReq.Width = kViewSize;
                    rsReq.Height = kViewSize;
                    rsReq.Camera.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);
                    rsReq.Camera.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 4.5f),
                                                             glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                               glm::vec3(0.0f, 0.0f, 4.5f));
                    rsReq.ColorTarget = &colorRT;
                    rsReq.DepthTarget = &depthRT;
                    rsReq.Settings.EnableShadows = false;
                    rsReq.Settings.EnableSkybox = false;
                    rsReq.Settings.EnableParticles = false;
                    rsReq.Settings.EnableToneMapping = false;
                    rsReq.Settings.EnableTAA = false;
                    rsReq.CameraCut = true;

                    const RenderResult rsRes = rs.RenderView(rsWorld, rsReq);
                    std::string skinningFallbackMsg;
                    for (const auto& fb : rsRes.Fallbacks) {
                        std::string lower = fb;
                        for (char& ch : lower) {
                            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                        }
                        if (lower.find("skin") != std::string::npos ||
                            lower.find("bone") != std::string::npos ||
                            lower.find("skeletal") != std::string::npos) {
                            skinningFallbackMsg = fb;
                            break;
                        }
                    }
                    SKIN_CHECK(rsRes.Success && rsRes.ErrorMessage.empty() && skinningFallbackMsg.empty() && rsRes.DrawCallCount >= 2u,
                               ("Sub-test G3 RenderService executed native skins with zero blocker/skinning-fallback (err='" +
                                rsRes.ErrorMessage + "', skinFb='" + skinningFallbackMsg +
                                "', draws=" + std::to_string(rsRes.DrawCallCount) + ")").c_str());

                    const auto rsPx = readTextureBytes(&colorRT, 4u);
                    uint32_t centerIdx = (kViewSize / 2u) * kViewSize + (kViewSize / 2u);
                    SKIN_CHECK(rsPx.size() == kViewSize * kViewSize * 4u &&
                               rsPx[centerIdx * 4u + 2u] > 180u &&
                               rsPx[centerIdx * 4u + 2u] > rsPx[centerIdx * 4u + 0u] + 80u &&
                               rsPx[centerIdx * 4u + 2u] > rsPx[centerIdx * 4u + 1u] + 80u,
                                ("Sub-test G3 RenderService rendered deformed blue submesh at center (rgb=" +
                                 (rsPx.size() > centerIdx * 4u + 3u
                                     ? (std::to_string(rsPx[centerIdx * 4u + 0u]) + "," +
                                        std::to_string(rsPx[centerIdx * 4u + 1u]) + "," +
                                        std::to_string(rsPx[centerIdx * 4u + 2u]))
                                     : std::string("empty")) +
                                 ")").c_str());

                    // G3b (M22-D1.3): Extracted BoneLOD (pruned weighted leaf bone + full-length ancestor fallback + picker)
                    {
                        auto rig4 = std::make_shared<Skeleton>("GPUBoneLODRig4");
                        for (int b = 0; b < 4; ++b) {
                            Bone bn;
                            bn.Name = "B" + std::to_string(b);
                            bn.ParentID = b - 1;
                            bn.HasExplicitBindTRS = true;
                            bn.BindTranslation = glm::vec3(0.0f);
                            bn.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                            bn.BindScale = glm::vec3(1.0f);
                            bn.LocalTransform = glm::mat4(1.0f);
                            rig4->AddBone(bn);
                        }
                        rig4->ComputeInverseBindMatrices();

                        SkeletalMeshData md4;
                        md4.Name = "GPUBoneLODQuad";
                        md4.SkeletonRef = rig4;
                        const glm::vec3 qC[4] = {
                            { -3.0f, -0.9f, 0.0f }, { -1.0f, -0.9f, 0.0f },
                            { -1.0f, +0.9f, 0.0f }, { -3.0f, +0.9f, 0.0f }
                        };
                        for (int c = 0; c < 4; ++c) {
                            SkeletalVertex sv;
                            sv.Position = qC[c];
                            sv.Normal = { 0.0f, 0.0f, 1.0f };
                            sv.Tangent = { 1.0f, 0.0f, 0.0f, 1.0f };
                            sv.TexCoord = { 0.0f, 0.0f };
                            sv.Color = { 1.0f, 1.0f, 1.0f, 1.0f };
                            sv.AddBoneData(3u, 1.0f); // Weighted to leaf bone 3 (pruned when ActiveBoneCount=2)
                            sv.NormalizeWeights(0);
                            md4.Vertices.push_back(sv);
                        }
                        md4.Indices = { 0u, 1u, 2u, 0u, 2u, 3u };
                        md4.Submeshes = { { 0u, 6u, 0u } };
                        md4.MaterialSlots = { { "slot_0", "Mat", "" } };
                        md4.ComputeJointInfluenceBounds();
                        auto skel4 = SkeletalMesh::Create(md4);
                        SKIN_CHECK(skel4 != nullptr, "G3b created 4-bone un-remapped SkeletalMesh");

                        AnimationClipDefinition clip4;
                        clip4.Id = "g3b-lod-clip";
                        clip4.Name = "LODShift";
                        clip4.Duration = 1.0f;
                        clip4.FrameRate = 60.0f;
                        {
                            AnimationChannel ch1;
                            ch1.BoneName = "B1"; // Retained ancestor moves X by +2.0 so quad centers at X = 0
                            ch1.Positions = { {0.0f, {2.0f, 0.0f, 0.0f}}, {1.0f, {2.0f, 0.0f, 0.0f}} };
                            clip4.Channels.push_back(ch1);
                        }
                        AnimatorControllerDefinition ctrl4;
                        ctrl4.Id = "g3b-lod-ctrl";
                        ctrl4.Name = "LODShiftCtrl";
                        ctrl4.EntryStateId = "s0";
                        ctrl4.States = { {"s0", "Shift", AnimationNodeType::Clip, "inline:g3b", 1.0f, true} };
                        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips4{
                            {"inline:g3b", [&]() {
                                auto clip = std::make_shared<AnimationClip>(clip4.Name, clip4.Duration, clip4.FrameRate);
                                clip->ReplaceChannels(clip4.Channels, rig4.get());
                                return clip;
                            }()}
                        };
                        auto sm4 = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl4, rig4, "", nullptr, &clips4);
                        SKIN_CHECK(sm4 != nullptr, "G3b compiled state machine");

                        auto lodScene = std::make_shared<Scene>();
                        auto lodActor = lodScene->CreateEntity("GPULODActor");
                        auto lodAnim = std::make_shared<Animator>(rig4);
                        lodAnim->SetStateMachine(sm4);
                        auto& smComp = lodActor.AddComponent<SkeletalMeshComponent>(skel4);
                        smComp.Color1 = glm::vec4(0.05f, 1.0f, 0.1f, 1.0f);
                        smComp.PatternMode = 3;
                        auto& acComp = lodActor.AddComponent<AnimatorComponent>(lodAnim);
                        acComp.AllowSceneEventDispatch = false;
                        acComp.ActiveBoneCount = 2; // Prune B2 & B3; B3 must rigidly inherit B1's +2.0 X translation!

                        lodScene->OnRuntimeStart(nullptr);
                        lodScene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
                        lodScene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
                        SceneExtractionOptions lodExtOpts;
                        lodExtOpts.UpdateTransforms = false;
                        lodExtOpts.PresentationAlphaOverride = 1.0f;
                        RenderWorld lodWorld = ExtractRenderWorld(*lodScene, lodExtOpts);
                        SKIN_CHECK(lodWorld.Skins.size() == 1 && lodWorld.Skins[0].CurrPalette.size() == 4u &&
                                   lodWorld.Skins[0].HasMotionHistory,
                                   "G3b extracted full 4-joint palette on ActiveBoneCount=2");
                        lodWorld.Skins[0].SubmeshMaterials[0].RHIMaterialAsset = greenMatG;
                        lodWorld.DirectionalLight = RenderDirectionalLight{};
                        lodWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.2f, 0.5f, 1.0f));
                        lodWorld.DirectionalLight->Intensity = 3.0f;
                        lodWorld.DirectionalLight->CastsShadows = false;

                        const RenderResult lodRes = rs.RenderView(lodWorld, rsReq);
                        SKIN_CHECK(lodRes.Success && lodRes.ErrorMessage.empty() && lodRes.DrawCallCount >= 1u,
                                   "G3b native render of full-palette BoneLOD mesh succeeded without errors");
                        const auto lodPx = readTextureBytes(&colorRT, 4u);
                        SKIN_CHECK(lodPx.size() == kViewSize * kViewSize * 4u &&
                                   lodPx[centerIdx * 4u + 1u] > 180u &&
                                   lodPx[centerIdx * 4u + 1u] > lodPx[centerIdx * 4u + 0u] + 80u,
                                   "G3b rendered green quad shifted rigidly to center via BoneLOD ancestor fallback");
                        lodScene->OnRuntimeStop(nullptr);
                    }

                    // G3c (M23-B2): Cooked Skeletal AutoLOD + Compact Prefix BoneLODPlan across multiple poses & fallback
                    {
                        const CookedSkeletalLODTestFixture fix = BuildCookedSkeletalLODTestFixture();
                        SKIN_CHECK(fix.Mesh != nullptr && fix.StateMachine != nullptr && fix.Mesh->GetLODCount() >= 3u,
                                   "G3c cooked 2-slot 6-bone SkeletalMesh with >= 3 LOD levels");
                        const auto view0 = fix.Mesh->ResolveLODLevel(0u);
                        const auto view2 = fix.Mesh->ResolveLODLevel(2u);
                        SKIN_CHECK(!view0.CompactPrefixPalette && view2.SelectedLOD == 2u &&
                                   view2.CompactPrefixPalette && view2.ActiveBoneCount == 3u &&
                                   view2.Indices.size() < view0.Indices.size() &&
                                   view2.Submeshes.size() == 2u,
                                   "G3c LOD2 has decimated triangles, 2 preserved material slots, and compact prefix ActiveBoneCount=3");

                        auto scene = std::make_shared<Scene>();
                        auto actor = scene->CreateEntity("M23B2CookedActor");
                        auto anim = std::make_shared<Animator>(fix.Rig);
                        anim->SetStateMachine(fix.StateMachine);
                        auto& smComp = actor.AddComponent<SkeletalMeshComponent>(fix.Mesh);
                        auto& acComp = actor.AddComponent<AnimatorComponent>(anim);
                        acComp.AllowSceneEventDispatch = false;

                        scene->OnRuntimeStart(nullptr);
                        auto stepTicks = [&](bool poseRight) {
                            acComp.SetBool("PoseRight", poseRight);
                            for (int k = 0; k < 3; ++k) {
                                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
                            }
                        };

                        auto renderAt = [&](uint32_t lodIndex, bool expectCompact, uint32_t expectedBones,
                                            std::vector<uint8_t>& outPixels) -> bool {
                            SceneExtractionOptions opts;
                            opts.UpdateTransforms = false;
                            opts.PresentationAlphaOverride = 1.0f;
                            RenderWorld rw = ExtractRenderWorld(*scene, opts);
                            SKIN_CHECK(rw.Skins.size() == 1u &&
                                       rw.Skins[0].SelectedLOD == lodIndex &&
                                       rw.Skins[0].CompactPrefixPalette == expectCompact &&
                                       rw.Skins[0].CurrPalette.size() == expectedBones &&
                                       !rw.Skins[0].UsedLODFallback,
                                       ("G3c extracted LOD" + std::to_string(lodIndex) +
                                        " paletteCount=" + std::to_string(rw.Skins[0].CurrPalette.size())).c_str());
                            rw.Skins[0].SubmeshMaterials[0].RHIMaterialAsset = redMatG;
                            rw.Skins[0].SubmeshMaterials[1].RHIMaterialAsset = greenMatG;
                            rw.DirectionalLight = RenderDirectionalLight{};
                            rw.DirectionalLight->Direction = glm::normalize(glm::vec3(0.2f, 0.5f, 1.0f));
                            rw.DirectionalLight->Intensity = 3.0f;
                            rw.DirectionalLight->CastsShadows = false;
                            const RenderResult res = rs.RenderView(rw, rsReq);
                            SKIN_CHECK(res.Success && res.ErrorMessage.empty() && !device.GetFirstError().has_value(),
                                       ("G3c rendered LOD" + std::to_string(lodIndex) + " cleanly with 0 RHI errors").c_str());
                            outPixels = readTextureBytes(&colorRT, 4u);
                            return !outPixels.empty();
                        };

                        const size_t pxLeftIdx = (kViewSize / 2u) * kViewSize + (kViewSize * 22u / 100u);
                        const size_t pxCenterIdx = (kViewSize / 2u) * kViewSize + (kViewSize / 2u);
                        const size_t pxRightIdx = (kViewSize / 2u) * kViewSize + (kViewSize * 78u / 100u);
                        auto isRed = [](const std::vector<uint8_t>& px, size_t idx) {
                            return px[idx * 4u + 0u] > 170u && px[idx * 4u + 0u] > px[idx * 4u + 1u] + 80u;
                        };
                        auto isGreen = [](const std::vector<uint8_t>& px, size_t idx) {
                            return px[idx * 4u + 1u] > 170u && px[idx * 4u + 1u] > px[idx * 4u + 0u] + 80u;
                        };

                        // Pose A (shifted left): slot_0 red on left, slot_1 green at center
                        stepTicks(false);
                        std::vector<uint8_t> pxA0, pxA2;
                        smComp.ForcedLOD = 0;
                        SKIN_CHECK(renderAt(0u, false, 6u, pxA0), "G3c Pose A LOD0 rendered");
                        smComp.ForcedLOD = 2;
                        SKIN_CHECK(renderAt(2u, true, 3u, pxA2), "G3c Pose A LOD2 rendered");
                        SKIN_CHECK(isRed(pxA0, pxLeftIdx) && isGreen(pxA0, pxCenterIdx) &&
                                   isRed(pxA2, pxLeftIdx) && isGreen(pxA2, pxCenterIdx),
                                   "G3c Pose A parity: LOD0 (6 bones) & LOD2 (compact 3 bones) render red slot_0 left + green slot_1 center");

                        // Pose B (shifted right): slot_0 red at center, slot_1 green on right
                        stepTicks(true);
                        std::vector<uint8_t> pxB0, pxB2;
                        smComp.ForcedLOD = 0;
                        SKIN_CHECK(renderAt(0u, false, 6u, pxB0), "G3c Pose B LOD0 rendered");
                        smComp.ForcedLOD = 2;
                        SKIN_CHECK(renderAt(2u, true, 3u, pxB2), "G3c Pose B LOD2 rendered");
                        SKIN_CHECK(isRed(pxB0, pxCenterIdx) && isGreen(pxB0, pxRightIdx) &&
                                   isRed(pxB2, pxCenterIdx) && isGreen(pxB2, pxRightIdx),
                                   "G3c Pose B parity: LOD0 (6 bones) & LOD2 (compact 3 bones) shift red slot_0 center + green slot_1 right");

                        // Incompatible derived LOD2 (corrupt BoneLODLayoutHash) must select valid base LOD0 with diagnostic
                        SkeletalMeshData badData = fix.RawDecodedData;
                        badData.LODChain = std::make_shared<SkeletalMeshLODChain>(*fix.Mesh->GetLODChain());
                        badData.LODChain->Levels[2].BoneLODLayoutHash ^= 0x12345678u;
                        auto badMesh = SkeletalMesh::Create(badData);
                        SKIN_CHECK(badMesh != nullptr, "G3c created mesh with tampered derived LOD2");
                        smComp.ReplaceMesh(badMesh);
                        smComp.ForcedLOD = 2;
                        SceneExtractionOptions badOpts;
                        badOpts.UpdateTransforms = false;
                        badOpts.PresentationAlphaOverride = 1.0f;
                        RenderWorld badWorld = ExtractRenderWorld(*scene, badOpts);
                        SKIN_CHECK(badWorld.Skins.size() == 1u &&
                                   badWorld.Skins[0].SelectedLOD == 0u &&
                                   badWorld.Skins[0].UsedLODFallback &&
                                   !badWorld.Skins[0].LODDiagnostic.empty() &&
                                   badWorld.Skins[0].CurrPalette.size() == 6u,
                                   "G3c incompatible derived LOD2 fell back to base LOD0 (6 bones) with diagnostic");
                        badWorld.Skins[0].SubmeshMaterials[0].RHIMaterialAsset = redMatG;
                        badWorld.Skins[0].SubmeshMaterials[1].RHIMaterialAsset = greenMatG;
                        badWorld.DirectionalLight = RenderDirectionalLight{};
                        badWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.2f, 0.5f, 1.0f));
                        badWorld.DirectionalLight->Intensity = 3.0f;
                        badWorld.DirectionalLight->CastsShadows = false;
                        const RenderResult badRes = rs.RenderView(badWorld, rsReq);
                        SKIN_CHECK(badRes.Success && badRes.ErrorMessage.empty() && !device.GetFirstError().has_value(),
                                   "G3c incompatible LOD fallback rendered valid base LOD0 cleanly with 0 RHI errors");

                        scene->OnRuntimeStop(nullptr);
                    }
                    rs.Shutdown();
                }
            }

            return true;
        };
        SKIN_CHECK(runSceneRendererSkinnedPasses(), "Live RHISceneRenderer skinned pass suite succeeded");

        // =====================================================================
        // Sub-test G4 (M19-02.10): RHIDevice Epoch Reset Invalidation & Recovery
        // =====================================================================
        {
            const uint64_t oldEpoch = device.GetEpoch();
            std::vector<RHISkinnedVertex3D> resetVerts;
            std::vector<uint32_t> resetIndices = { 0u, 1u, 2u, 0u, 2u, 3u };
            const glm::vec3 corners[4] = {
                { -0.85f, -0.85f, 0.0f }, { 0.85f, -0.85f, 0.0f },
                {  0.85f,  0.85f, 0.0f }, { -0.85f,  0.85f, 0.0f }
            };
            for (int c = 0; c < 4; ++c) {
                RHISkinnedVertex3D v{};
                v.Position = corners[c];
                v.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                v.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                v.TexCoord = glm::vec2(0.0f);
                v.Color = glm::vec4(1.0f);
                v.JointIndices = glm::uvec4(0u, 0u, 0u, 0u);
                v.JointWeights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                resetVerts.push_back(v);
            }
            const std::vector<RHISkinnedSubmesh> resetSubmeshes = {
                { "ResetQuad", "slot_0", 0u, 0u, 6u, 0u, 4u, glm::vec3(-1.0f), glm::vec3(1.0f) }
            };
            {
                RHISkinnedMesh survivorMesh;
                SKIN_CHECK(survivorMesh.Init(resetVerts, resetIndices, resetSubmeshes, "EpochSurvivorMesh") &&
                           survivorMesh.IsValid() && survivorMesh.GetDeviceEpoch() == oldEpoch,
                           "Sub-test G4 survivor RHISkinnedMesh created on old epoch");

                RHIPipelineCache::Get().Clear();
                RHIShaderCompiler::Get().Shutdown();
                device.WaitIdle();
                device.Shutdown();
                SKIN_CHECK(!survivorMesh.IsValid(), "Sub-test G4 survivor invalidated upon device Shutdown");
            }

            SKIN_CHECK(device.Init(devDesc) && device.GetEpoch() > oldEpoch,
                       "Sub-test G4 re-initialized RHIDevice on incremented Epoch");
            SKIN_CHECK(RHIShaderCompiler::Get().Init(), "Sub-test G4 re-initialized shader compiler");

            JobSystem::Init(1);
            struct EpochRecoveryGuard {
                RHISceneRenderer Renderer;
                ~EpochRecoveryGuard() {
                    RHIDevice::Get().WaitIdle();
                    Renderer.Shutdown();
                    RHIMaterial::ReleaseDefaultTextures();
                    ScriptHotReloadManager::Get().Shutdown();
                    JobSystem::Shutdown();
                }
            } recoveryGuard;
            SKIN_CHECK(recoveryGuard.Renderer.Init(device, false), "Sub-test G4 re-initialized RHISceneRenderer");

            RHISkinnedMesh recoveredMesh;
            SKIN_CHECK(recoveredMesh.Init(resetVerts, resetIndices, resetSubmeshes, "EpochRecoveredMesh") &&
                       recoveredMesh.IsValid() && recoveredMesh.GetDeviceEpoch() == device.GetEpoch(),
                       "Sub-test G4 created fresh RHISkinnedMesh on new epoch");

            RHITexture recColor, recDepth;
            SKIN_CHECK(recColor.Init(RHITextureDesc::RenderTarget2D(64u, 64u, RHITextureFormat::RGBA8_UNORM, "EpochRecColor")) &&
                       recDepth.Init(RHITextureDesc::DepthStencil2D(64u, 64u, RHITextureFormat::D32_FLOAT, "EpochRecDepth")),
                       "Sub-test G4 created new-epoch color & depth targets");

            RHIMaterialDesc recMatDesc;
            recMatDesc.SurfaceType = SurfaceType::Opaque;
            recMatDesc.CullMode = CullMode::None;
            recMatDesc.BaseColor = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
            recMatDesc.EmissiveColor = glm::vec3(1.0f, 0.0f, 0.0f);
            recMatDesc.EmissiveIntensity = 1.0f;
            auto recMat = std::make_shared<RHIMaterial>(recMatDesc);

            RenderWorld recWorld;
            recWorld.SceneInstanceID = 999001ull;
            recWorld.SceneRevision = 1ull;
            RenderSkinInstance recSkin;
            recSkin.EntityID = 9900u;
            recSkin.StableUUID = UUID(9900ull);
            recSkin.NativeView = recoveredMesh.CaptureView();
            recSkin.CurrPalette = { PackMat3x4(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.0f))) };
            recSkin.PrevPalette = recSkin.CurrPalette;
            recSkin.WorldBoundsMin = glm::vec3(-1.0f);
            recSkin.WorldBoundsMax = glm::vec3(1.0f);
            recSkin.HasValidBounds = true;
            recSkin.Visible = true;
            recSkin.SubmeshMaterials = { RenderMaterialData{} };
            recSkin.SubmeshMaterials[0].RHIMaterialAsset = recMat;
            recWorld.Skins = { recSkin };

            PerspectiveCamera recCam(55.0f, 1.0f, 0.1f, 100.0f);
            recCam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 3.5f),
                                               glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                 glm::vec3(0.0f, 0.0f, 3.5f));
            SceneRenderSettings recSettings;
            recSettings.EnableShadows = false;
            recSettings.EnableSkybox = false;
            recSettings.EnableParticles = false;
            recSettings.EnableToneMapping = false;
            recSettings.EnableTAA = false;

            recoveryGuard.Renderer.RenderWorldView(recWorld, recCam, &recColor, &recDepth, recSettings, nullptr, nullptr, true);
            SKIN_CHECK(recoveryGuard.Renderer.WasLastRenderSuccessful(), "Sub-test G4 post-epoch render succeeded");

            RHIBufferDesc rbDesc;
            rbDesc.Size = 64u * 64u * 4u;
            rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
            RHIBuffer rb;
            RHICommandBuffer rbCmd;
            SKIN_CHECK(rb.Init(rbDesc) && rbCmd.Init() && rbCmd.Begin(), "Sub-test G4 readback begin");
            nri::TextureDataLayoutDesc layout{};
            layout.rowPitch = 64u * 4u;
            layout.slicePitch = 64u * 64u * 4u;
            nri::TextureRegionDesc region{};
            region.width = 64u;
            region.height = 64u;
            region.depth = 1u;
            rbCmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *recColor.GetNative(), region);
            rbCmd.TransitionTexture(recColor.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResource);
            SKIN_CHECK(rbCmd.End() && rbCmd.Submit() && device.WaitIdle(), "Sub-test G4 readback sync");
            const uint8_t* ptr = static_cast<const uint8_t*>(rb.Map());
            SKIN_CHECK(ptr != nullptr, "Sub-test G4 mapped readback buffer");
            const size_t cIdx = (32u * 64u + 32u) * 4u;
            SKIN_CHECK(ptr[cIdx + 0u] > 200u && ptr[cIdx + 1u] < 40u && ptr[cIdx + 2u] < 40u,
                       "Sub-test G4 rendered recovered skinned quad pixels after RHIDevice epoch reset");
            rb.Unmap();
        }

        SKIN_CHECK(!device.GetFirstError().has_value(),
                   "Zero RHI/NRI/API validation errors reported during skinned GPU test");
        return true;
    }

    // =========================================================================
    // OpenGL Compatibility Adapter & >128-Joint Handling (M19-02.10)
    // =========================================================================
    bool RunOpenGLCompatibilitySkinningTests() {
        WindowProps props;
        props.Width = 128;
        props.Height = 128;
        props.Maximized = false;
        props.GraphicsBackend = GraphicsAPI::OpenGL;
        Window window(props);
        SKIN_CHECK(RenderCommand::Init(reinterpret_cast<GLProcAddressFn>(glfwGetProcAddress)),
                   "GL test initialized RenderCommand");

        struct GLGuard {
            ~GLGuard() {
                RenderService::Get().Shutdown();
                ClearGLSkeletalMeshVAOCache();
            }
        } glGuard;

        auto& rs = RenderService::Get();
        SKIN_CHECK(rs.Init(), "GL test RenderService::Init succeeded");
        auto fbo = Framebuffer::Create({ 128u, 128u, 1u, false });
        SKIN_CHECK(fbo != nullptr, "GL test created offscreen 128x128 Framebuffer");

        auto readGLPixels = [&]() -> std::vector<uint8_t> {
            fbo->Bind();
            std::vector<uint8_t> pixels(128u * 128u * 4u, 0u);
            glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            fbo->Unbind();
            return pixels;
        };

        auto planeVAO = PrimitiveMesh::CreatePlane();
        SKIN_CHECK(planeVAO != nullptr, "GL test created receiver floor plane VAO");

        // GL1: <=128-joint deformed skin + cast directional shadow onto floor plane
        {
            auto rig2 = std::make_shared<Skeleton>("GLRig2");
            Bone b0; b0.Name = "Root"; b0.ParentID = -1; b0.HasExplicitBindTRS = true; b0.LocalTransform = glm::mat4(1.0f);
            Bone b1; b1.Name = "Shift"; b1.ParentID = 0; b1.HasExplicitBindTRS = true; b1.LocalTransform = glm::mat4(1.0f);
            rig2->AddBone(b0);
            rig2->AddBone(b1);
            rig2->ComputeInverseBindMatrices();

            SkeletalMeshData md2;
            md2.Name = "GLQuad2";
            md2.SkeletonRef = rig2;
            const glm::vec3 corners[4] = {
                { -2.0f, 0.0f, -0.8f }, { -0.4f, 0.0f, -0.8f },
                { -0.4f, 0.0f, +0.8f }, { -2.0f, 0.0f, +0.8f }
            };
            for (int c = 0; c < 4; ++c) {
                SkeletalVertex v;
                v.Position = corners[c];
                v.Normal = glm::vec3(0.0f, 1.0f, 0.0f);
                v.TexCoord = glm::vec2(0.0f);
                v.Color = glm::vec4(1.0f);
                v.AddBoneData(1u, 1.0f);
                v.NormalizeWeights(0);
                md2.Vertices.push_back(v);
            }
            md2.Indices = { 0u, 1u, 2u, 0u, 2u, 3u };
            md2.Submeshes = { { 0u, 6u, 0u } };
            md2.MaterialSlots = { { "slot_0", "Mat", "" } };
            md2.ComputeJointInfluenceBounds();
            auto skel2 = SkeletalMesh::Create(md2);
            SKIN_CHECK(skel2 != nullptr, "GL1 created 2-bone SkeletalMesh");

            RenderWorld world;
            world.DirectionalLight = RenderDirectionalLight{};
            world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.0f, 1.0f, 0.1f));
            world.DirectionalLight->Intensity = 1.2f;
            world.DirectionalLight->CastsShadows = true;
            world.DirectionalLight->MaxShadowDistance = 30.0f;

            RenderMeshInstance floorMesh;
            floorMesh.EntityID = 10u;
            floorMesh.GLMesh = planeVAO;
            floorMesh.WorldTransform = glm::scale(glm::mat4(1.0f), glm::vec3(16.0f, 1.0f, 16.0f));
            floorMesh.Material.AlbedoColor = glm::vec4(0.85f, 0.85f, 0.85f, 1.0f);
            floorMesh.Material.PatternMode = 3;
            floorMesh.CastsShadows = false;
            world.Meshes = { floorMesh };

            RenderSkinInstance glSkin;
            glSkin.EntityID = 11u;
            glSkin.SourceSkinnedMesh = skel2;
            glSkin.Visible = true;
            glSkin.CastsShadows = true;
            glSkin.Color = glm::vec4(1.0f, 0.1f, 0.1f, 1.0f);
            glSkin.BoneMatrices = {
                glm::mat4(1.0f),
                glm::translate(glm::mat4(1.0f), glm::vec3(+1.2f, 1.6f, 0.0f)) // Shift to x in [-0.8, +0.8], y=1.6 above floor!
            };
            world.Skins = { glSkin };

            ViewRequest req;
            req.Width = 128u;
            req.Height = 128u;
            req.GLTargetFBO = fbo;
            req.Camera.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);
            req.Camera.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 5.5f, 6.5f),
                                                   glm::vec3(0.0f, 0.2f, 0.0f),
                                                   glm::vec3(0.0f, 1.0f, 0.0f)),
                                     glm::vec3(0.0f, 5.5f, 6.5f));
            req.Settings.EnableSkybox = false;
            req.Settings.EnableParticles = false;

            req.Settings.EnableShadows = false;
            const RenderResult resOff = rs.RenderView(world, req);
            SKIN_CHECK(resOff.Success && resOff.DrawCallCount >= 2u, "GL1 shadow-off render succeeded");
            const auto pxOff = readGLPixels();

            req.Settings.EnableShadows = true;
            const RenderResult resOn = rs.RenderView(world, req);
            SKIN_CHECK(resOn.Success && resOn.DrawCallCount >= 2u, "GL1 shadow-on render succeeded");
            const auto pxOn = readGLPixels();
            SKIN_CHECK(glGetError() == GL_NO_ERROR, "GL1 completed with GL_NO_ERROR");

            glm::uvec3 maxRedDiffPixel(0u);
            int bestRedScore = -1000;
            uint32_t redSkinPx = 0u, shadowedFloorPx = 0u;
            for (size_t i = 0; i < 128u * 128u; ++i) {
                const size_t o = i * 4u;
                const int r = pxOn[o + 0u];
                const int g = pxOn[o + 1u];
                const int b = pxOn[o + 2u];
                if (r - std::max(g, b) > bestRedScore) {
                    bestRedScore = r - std::max(g, b);
                    maxRedDiffPixel = glm::uvec3(r, g, b);
                }
                if (r > 140 && r > std::max(g, b) + 45) {
                    ++redSkinPx;
                }
                const int lumOff = int(pxOff[o + 0u]) + pxOff[o + 1u] + pxOff[o + 2u];
                const int lumOn = int(pxOn[o + 0u]) + pxOn[o + 1u] + pxOn[o + 2u];
                if (lumOff > lumOn + 30) {
                    ++shadowedFloorPx;
                }
            }
            const auto centerP = &pxOn[(64u * 128u + 64u) * 4u];
            SKIN_CHECK(redSkinPx >= 12u && shadowedFloorPx >= 8u,
                       ("GL1 deformed skinned quad + shadow darkened receiver floor (redPx=" +
                        std::to_string(redSkinPx) + ", shadowPx=" + std::to_string(shadowedFloorPx) +
                        ", bestRedRgb=" + std::to_string(maxRedDiffPixel.x) + "," +
                        std::to_string(maxRedDiffPixel.y) + "," + std::to_string(maxRedDiffPixel.z) +
                        ", centerRgb=" + std::to_string(centerP[0]) + "," +
                        std::to_string(centerP[1]) + "," + std::to_string(centerP[2]) + ")").c_str());
        }

        // GL2: >128-joint (140 joints) clamped cleanly without origin implosion + fallback diagnostic
        {
            auto rig140 = std::make_shared<Skeleton>("GLRig140");
            for (int b = 0; b < 140; ++b) {
                Bone bone;
                bone.Name = "B" + std::to_string(b);
                bone.ParentID = b - 1;
                bone.HasExplicitBindTRS = true;
                bone.LocalTransform = glm::mat4(1.0f);
                rig140->AddBone(bone);
            }
            rig140->ComputeInverseBindMatrices();

            SkeletalMeshData md140;
            md140.Name = "GLQuad140";
            md140.SkeletonRef = rig140;
            const glm::vec3 corners140[4] = {
                { -1.0f, -1.0f, 0.0f }, { +1.0f, -1.0f, 0.0f },
                { +1.0f, +1.0f, 0.0f }, { -1.0f, +1.0f, 0.0f }
            };
            for (int c = 0; c < 4; ++c) {
                SkeletalVertex v;
                v.Position = corners140[c];
                v.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                v.TexCoord = glm::vec2(0.0f);
                v.Color = glm::vec4(1.0f);
                v.AddBoneData(1u, 0.5f);
                v.AddBoneData(135u, 0.5f); // Beyond GL MAX_BONES=128 -> must clamp & renormalize joint 1!
                v.NormalizeWeights(0);
                md140.Vertices.push_back(v);
            }
            md140.Indices = { 0u, 1u, 2u, 0u, 2u, 3u };
            md140.Submeshes = { { 0u, 6u, 0u } };
            md140.MaterialSlots = { { "slot_0", "Mat", "" } };
            md140.ComputeJointInfluenceBounds();
            auto skel140 = SkeletalMesh::Create(md140);
            SKIN_CHECK(skel140 != nullptr, "GL2 created 140-joint SkeletalMesh");

            const auto compat = InspectGLSkeletalMeshCompatibility(*skel140, 140u);
            SKIN_CHECK(compat.ExceedsLegacyBoneLimit &&
                       compat.Diagnostic.find("GL_SKINNING_BONE_LIMIT_CLAMPED") != std::string::npos,
                       "GL2 InspectGLSkeletalMeshCompatibility flagged 140-joint rig");

            RenderWorld world140;
            world140.DirectionalLight = RenderDirectionalLight{};
            world140.DirectionalLight->Direction = glm::normalize(glm::vec3(0.2f, 0.5f, 1.0f));
            world140.DirectionalLight->Intensity = 1.2f;
            world140.DirectionalLight->CastsShadows = false;

            RenderSkinInstance skin140;
            skin140.EntityID = 21u;
            skin140.SourceSkinnedMesh = skel140;
            skin140.Visible = true;
            skin140.CastsShadows = false;
            skin140.Color = glm::vec4(0.05f, 1.0f, 0.05f, 1.0f);
            skin140.BoneMatrices.assign(140u, glm::mat4(1.0f));
            skin140.BoneMatrices[1] = glm::translate(glm::mat4(1.0f), glm::vec3(+2.0f, 0.0f, 0.0f));
            skin140.BoneMatrices[135] = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -10.0f, 0.0f));
            world140.Skins = { skin140 };

            ViewRequest req140;
            req140.Width = 128u;
            req140.Height = 128u;
            req140.GLTargetFBO = fbo;
            req140.Camera.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);
            req140.Camera.SetViewMatrix(glm::lookAtRH(glm::vec3(+2.0f, 0.0f, 4.0f),
                                                      glm::vec3(+2.0f, 0.0f, 0.0f),
                                                      glm::vec3(0.0f, 1.0f, 0.0f)),
                                        glm::vec3(+2.0f, 0.0f, 4.0f));
            req140.Settings.EnableShadows = false;
            req140.Settings.EnableSkybox = false;
            req140.Settings.EnableParticles = false;

            const RenderResult res140 = rs.RenderView(world140, req140);
            const bool hasClampFb = std::any_of(
                res140.Fallbacks.begin(), res140.Fallbacks.end(),
                [](const std::string& f) { return f.find("GL_SKINNING_BONE_LIMIT_CLAMPED") != std::string::npos; });
            SKIN_CHECK(res140.Success && res140.UsedFallback && hasClampFb &&
                       res140.ErrorMessage.find("GL_SKINNING_BONE_LIMIT_CLAMPED") != std::string::npos,
                       "GL2 reported GL_SKINNING_BONE_LIMIT_CLAMPED fallback and diagnostic");

            const auto px140 = readGLPixels();
            SKIN_CHECK(glGetError() == GL_NO_ERROR, "GL2 completed with GL_NO_ERROR");
            const size_t midIdx = (64u * 128u + 64u) * 4u;
            SKIN_CHECK(px140[midIdx + 1u] > 140u &&
                       px140[midIdx + 1u] > std::max(px140[midIdx + 0u], px140[midIdx + 2u]) + 45u,
                       ("GL2 clamped 140-joint vertex retained valid renormalized joint-1 green pose without origin implosion (rgb=" +
                        std::to_string(px140[midIdx + 0u]) + "," +
                        std::to_string(px140[midIdx + 1u]) + "," +
                        std::to_string(px140[midIdx + 2u]) + ")").c_str());
        }

        std::cout << "  [SkinnedGPU] OpenGL Compatibility (>128-joint clamp + deformed shadow parity) PASS\n";

        // GL3 (M22-D1.3): OpenGL compatibility renders pruned-bone SkeletalMesh using BoneLOD full-palette fallback
        {
            auto rigGL3 = std::make_shared<Skeleton>("GLBoneLODRig3");
            for (int b = 0; b < 3; ++b) {
                Bone bn;
                bn.Name = "B" + std::to_string(b);
                bn.ParentID = b - 1;
                bn.HasExplicitBindTRS = true;
                bn.BindTranslation = glm::vec3(0.0f);
                bn.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                bn.BindScale = glm::vec3(1.0f);
                bn.LocalTransform = glm::mat4(1.0f);
                rigGL3->AddBone(bn);
            }
            rigGL3->ComputeInverseBindMatrices();

            SkeletalMeshData mdGL3;
            mdGL3.Name = "GLBoneLODQuad";
            mdGL3.SkeletonRef = rigGL3;
            const glm::vec3 qC[4] = {
                { -2.8f, -0.9f, 0.0f }, { -1.2f, -0.9f, 0.0f },
                { -1.2f, +0.9f, 0.0f }, { -2.8f, +0.9f, 0.0f }
            };
            for (int c = 0; c < 4; ++c) {
                SkeletalVertex sv;
                sv.Position = qC[c];
                sv.Normal = { 0.0f, 0.0f, 1.0f };
                sv.TexCoord = { 0.0f, 0.0f };
                sv.Color = { 1.0f, 1.0f, 1.0f, 1.0f };
                sv.AddBoneData(2u, 1.0f); // Weighted to pruned leaf bone B2
                sv.NormalizeWeights(0);
                mdGL3.Vertices.push_back(sv);
            }
            mdGL3.Indices = { 0u, 1u, 2u, 0u, 2u, 3u };
            mdGL3.Submeshes = { { 0u, 6u, 0u } };
            mdGL3.MaterialSlots = { { "slot_0", "Mat", "" } };
            mdGL3.ComputeJointInfluenceBounds();
            auto skelGL3 = SkeletalMesh::Create(mdGL3);
            SKIN_CHECK(skelGL3 != nullptr, "GL3 created 3-bone BoneLOD SkeletalMesh");

            BoneLODPlan glPlan;
            const uint32_t keep[2] = { 0u, 1u };
            SKIN_CHECK(rigGL3->BuildBoneLODPlan(keep, glPlan) && !glPlan.IsFullSkeleton(),
                       "GL3 built ancestor-closed BoneLODPlan pruning B2");
            AnimationPose glPose;
            SKIN_CHECK(glPose.InitFromSkeletonBindPose(*rigGL3), "GL3 initialized pose");
            glPose.Transforms[1].Translation = glm::vec3(2.0f, 0.0f, 0.0f); // Retained B1 shifts pruned B2 to X ~ 0
            std::vector<glm::mat4> glGlobals, glSkinMats;
            SKIN_CHECK(glPose.ComputeSkinningMatricesWithLOD(*rigGL3, glPlan, glGlobals, glSkinMats) &&
                       glSkinMats.size() == 3u,
                       "GL3 ComputeSkinningMatricesWithLOD produced full 3-joint palette");

            RenderWorld wGL3;
            wGL3.DirectionalLight = RenderDirectionalLight{};
            wGL3.DirectionalLight->Direction = glm::normalize(glm::vec3(0.2f, 0.5f, 1.0f));
            wGL3.DirectionalLight->Intensity = 1.2f;
            wGL3.DirectionalLight->CastsShadows = false;
            RenderSkinInstance sGL3;
            sGL3.EntityID = 31u;
            sGL3.SourceSkinnedMesh = skelGL3;
            sGL3.Visible = true;
            sGL3.CastsShadows = false;
            sGL3.Color = glm::vec4(0.1f, 0.2f, 1.0f, 1.0f);
            sGL3.BoneMatrices = std::move(glSkinMats);
            wGL3.Skins = { sGL3 };

            ViewRequest reqGL3;
            reqGL3.Width = 128u;
            reqGL3.Height = 128u;
            reqGL3.GLTargetFBO = fbo;
            reqGL3.Camera.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);
            reqGL3.Camera.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 4.0f),
                                                      glm::vec3(0.0f, 0.0f, 0.0f),
                                                      glm::vec3(0.0f, 1.0f, 0.0f)),
                                        glm::vec3(0.0f, 0.0f, 4.0f));
            reqGL3.Settings.EnableShadows = false;
            reqGL3.Settings.EnableSkybox = false;
            reqGL3.Settings.EnableParticles = false;

            const RenderResult resGL3 = rs.RenderView(wGL3, reqGL3);
            SKIN_CHECK(resGL3.Success && resGL3.DrawCallCount >= 1u && glGetError() == GL_NO_ERROR,
                       "GL3 rendered BoneLOD full-palette mesh cleanly with GL_NO_ERROR");
            const auto pxGL3 = readGLPixels();
            const size_t midIdxGL3 = (64u * 128u + 64u) * 4u;
            SKIN_CHECK(pxGL3[midIdxGL3 + 2u] > 140u &&
                       pxGL3[midIdxGL3 + 2u] > std::max(pxGL3[midIdxGL3 + 0u], pxGL3[midIdxGL3 + 1u]) + 45u,
                       "GL3 BoneLOD pruned leaf B2 followed retained B1 rigidly to center");
        }

        // GL4 (M23-B2): Cooked Skeletal AutoLOD + Compact Prefix BoneLODPlan across multiple poses & fallback
        {
            const CookedSkeletalLODTestFixture fixGL = BuildCookedSkeletalLODTestFixture();
            SKIN_CHECK(fixGL.Mesh != nullptr && fixGL.StateMachine != nullptr && fixGL.Mesh->GetLODCount() >= 3u,
                       "GL4 cooked 2-slot 6-bone SkeletalMesh with >= 3 LOD levels");

            auto glScene = std::make_shared<Scene>();
            auto actor = glScene->CreateEntity("M23B2GLActor");
            auto anim = std::make_shared<Animator>(fixGL.Rig);
            anim->SetStateMachine(fixGL.StateMachine);
            auto& smComp = actor.AddComponent<SkeletalMeshComponent>(fixGL.Mesh);
            smComp.Color1 = glm::vec4(0.1f, 0.25f, 1.0f, 1.0f);
            auto& acComp = actor.AddComponent<AnimatorComponent>(anim);
            acComp.AllowSceneEventDispatch = false;

            glScene->OnRuntimeStart(nullptr);
            auto stepGLTicks = [&](bool poseRight) {
                acComp.SetBool("PoseRight", poseRight);
                for (int k = 0; k < 3; ++k) {
                    glScene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
                }
            };

            ViewRequest reqGL4;
            reqGL4.Width = 128u;
            reqGL4.Height = 128u;
            reqGL4.GLTargetFBO = fbo;
            reqGL4.Camera.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);
            reqGL4.Camera.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 4.5f),
                                                      glm::vec3(0.0f, 0.0f, 0.0f),
                                                      glm::vec3(0.0f, 1.0f, 0.0f)),
                                        glm::vec3(0.0f, 0.0f, 4.5f));
            reqGL4.Settings.EnableShadows = false;
            reqGL4.Settings.EnableSkybox = false;
            reqGL4.Settings.EnableParticles = false;

            auto renderGLAt = [&](uint32_t lodIndex, bool expectCompact, uint32_t expectedBones,
                                  std::vector<uint8_t>& outPixels) -> bool {
                SceneExtractionOptions opts;
                opts.UpdateTransforms = false;
                opts.PresentationAlphaOverride = 1.0f;
                RenderWorld w = ExtractRenderWorld(*glScene, opts);
                SKIN_CHECK(w.Skins.size() == 1u &&
                           w.Skins[0].SelectedLOD == lodIndex &&
                           w.Skins[0].CompactPrefixPalette == expectCompact &&
                           w.Skins[0].BoneMatrices.size() == expectedBones &&
                           !w.Skins[0].UsedLODFallback,
                           ("GL4 extracted LOD" + std::to_string(lodIndex) +
                            " boneCount=" + std::to_string(w.Skins[0].BoneMatrices.size())).c_str());
                w.DirectionalLight = RenderDirectionalLight{};
                w.DirectionalLight->Direction = glm::normalize(glm::vec3(0.2f, 0.5f, 1.0f));
                w.DirectionalLight->Intensity = 1.2f;
                w.DirectionalLight->CastsShadows = false;
                const RenderResult res = rs.RenderView(w, reqGL4);
                SKIN_CHECK(res.Success && res.DrawCallCount >= 1u && glGetError() == GL_NO_ERROR,
                           ("GL4 rendered LOD" + std::to_string(lodIndex) + " cleanly with GL_NO_ERROR").c_str());
                outPixels = readGLPixels();
                return !outPixels.empty();
            };

            const size_t pxCenterIdx = (64u * 128u + 64u) * 4u;
            const size_t pxRightIdx = (64u * 128u + 96u) * 4u;
            const size_t pxLeftIdx = (64u * 128u + 32u) * 4u;
            auto isBlue = [](const std::vector<uint8_t>& px, size_t byteOff) {
                return px[byteOff + 2u] > 140u &&
                       px[byteOff + 2u] > std::max(px[byteOff + 0u], px[byteOff + 1u]) + 45u;
            };

            // Pose A (shifted left): panel spans left + center, right far side clear
            stepGLTicks(false);
            std::vector<uint8_t> pxA0, pxA2;
            smComp.ForcedLOD = 0;
            SKIN_CHECK(renderGLAt(0u, false, 6u, pxA0), "GL4 Pose A LOD0 rendered");
            smComp.ForcedLOD = 2;
            SKIN_CHECK(renderGLAt(2u, true, 3u, pxA2), "GL4 Pose A LOD2 rendered");
            SKIN_CHECK(isBlue(pxA0, pxLeftIdx) && isBlue(pxA0, pxCenterIdx) && !isBlue(pxA0, pxRightIdx) &&
                       isBlue(pxA2, pxLeftIdx) && isBlue(pxA2, pxCenterIdx) && !isBlue(pxA2, pxRightIdx),
                       "GL4 Pose A multi-pose parity: LOD0 (6 bones) & LOD2 (compact 3 bones) render shifted left");

            // Pose B (shifted right): panel spans center + right, left far side clear
            stepGLTicks(true);
            std::vector<uint8_t> pxB0, pxB2;
            smComp.ForcedLOD = 0;
            SKIN_CHECK(renderGLAt(0u, false, 6u, pxB0), "GL4 Pose B LOD0 rendered");
            smComp.ForcedLOD = 2;
            SKIN_CHECK(renderGLAt(2u, true, 3u, pxB2), "GL4 Pose B LOD2 rendered");
            SKIN_CHECK(!isBlue(pxB0, pxLeftIdx) && isBlue(pxB0, pxCenterIdx) && isBlue(pxB0, pxRightIdx) &&
                       !isBlue(pxB2, pxLeftIdx) && isBlue(pxB2, pxCenterIdx) && isBlue(pxB2, pxRightIdx),
                       "GL4 Pose B multi-pose parity: LOD0 (6 bones) & LOD2 (compact 3 bones) render shifted right");

            // Incompatible derived LOD2 fallback to base LOD0
            SkeletalMeshData badData = fixGL.RawDecodedData;
            badData.LODChain = std::make_shared<SkeletalMeshLODChain>(*fixGL.Mesh->GetLODChain());
            badData.LODChain->Levels[2].BoneLODLayoutHash ^= 0xCAFEBABEu;
            auto badMesh = SkeletalMesh::Create(badData);
            smComp.ReplaceMesh(badMesh);
            smComp.ForcedLOD = 2;
            SceneExtractionOptions badOpts;
            badOpts.UpdateTransforms = false;
            badOpts.PresentationAlphaOverride = 1.0f;
            RenderWorld badWorld = ExtractRenderWorld(*glScene, badOpts);
            SKIN_CHECK(badWorld.Skins.size() == 1u &&
                       badWorld.Skins[0].SelectedLOD == 0u &&
                       badWorld.Skins[0].UsedLODFallback &&
                       !badWorld.Skins[0].LODDiagnostic.empty() &&
                       badWorld.Skins[0].BoneMatrices.size() == 6u,
                       "GL4 incompatible derived LOD2 fell back to base LOD0 (6 bones) with diagnostic");
            badWorld.DirectionalLight = RenderDirectionalLight{};
            badWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.2f, 0.5f, 1.0f));
            badWorld.DirectionalLight->Intensity = 1.2f;
            badWorld.DirectionalLight->CastsShadows = false;
            const RenderResult badRes = rs.RenderView(badWorld, reqGL4);
            SKIN_CHECK(badRes.Success && badRes.DrawCallCount >= 1u && glGetError() == GL_NO_ERROR,
                       "GL4 incompatible LOD fallback rendered valid base LOD0 cleanly with GL_NO_ERROR");

            glScene->OnRuntimeStop(nullptr);
        }
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Kite::Log::Init();
    std::string mode = (argc > 1 && argv[1]) ? argv[1] : "all";
    for (char& c : mode) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    if (mode == "gl" || mode == "opengl") {
        if (!RunOpenGLCompatibilitySkinningTests()) return 1;
        std::cout << "[SkinnedGPU] OpenGL PASS\n";
        return 0;
    }
    if (!VerifyShaderReflectionDXILAndSPIRV()) {
        return 1;
    }
    if (mode == "dx12" || mode == "d3d12") {
        if (!RunBackendParityAndStress(Kite::RHI::RHIType::Direct3D12)) return 1;
        std::cout << "[SkinnedGPU] D3D12 PASS\n";
        return 0;
    }
    if (mode == "vulkan" || mode == "vk") {
        if (!RunBackendParityAndStress(Kite::RHI::RHIType::Vulkan)) return 1;
        std::cout << "[SkinnedGPU] Vulkan PASS\n";
        return 0;
    }
    std::cerr << "Specify 'dx12', 'vulkan', or 'gl' argument.\n";
    return 1;
}
