#include <Kite/GPUInstanceData.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/MeshResourceResolver.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/ScriptHotReloadManager.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#define IST_CHECK(cond, msg)                                                                   \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";    \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    const char* kComputeReadbackHLSL = R"HLSL(
#include "GPUInstanceCommon.hlsli"

#if defined(__spirv__)
struct ReadbackPush_t {
    uint InstanceIndex;
    uint LODIndex;
    uint Pad0;
    uint Pad1;
};
[[vk::push_constant]] ReadbackPush_t ReadbackPush;
#define u_InstanceIndex (ReadbackPush.InstanceIndex)
#define u_LODIndex      (ReadbackPush.LODIndex)
#else
cbuffer ReadbackPush : register(b0, space0) {
    uint u_InstanceIndex;
    uint u_LODIndex;
    uint u_Pad0;
    uint u_Pad1;
};
#endif

StructuredBuffer<GPUInstanceData> g_Instances : register(t0, space8);
ByteAddressBuffer g_GeometryArena             : register(t1, space8);
RWStructuredBuffer<uint4> g_Output            : register(u0, space2);

[numthreads(1, 1, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID) {
    GPUInstanceData inst = g_Instances[u_InstanceIndex];
    uint4 slice = KiteLoadGeometryLODSlice(g_GeometryArena, inst.ArenaOffsets.w, u_LODIndex);
    float4 worldCenter = KiteInstanceTransformPoint(inst, float3(0.0, 0.0, 0.0));
    float4 prevCenter  = KiteInstanceTransformPrevPoint(inst, float3(0.0, 0.0, 0.0));

    // Read first vertex position from vertex byte offset + slice BaseVertex (stride 64 bytes)
    uint vertByteAddr = inst.ArenaOffsets.x;
    uint3 rawVertPos  = g_GeometryArena.Load3(vertByteAddr);

    // Output layout:
    // [0]: IdentityAndGeneration
    // [1]: MaterialAndFlags
    // [2]: LOD slice (BaseIndex, IndexCount, asuint(BaseVertex), asuint(Error))
    // [3]: asuint(worldCenter)
    // [4]: asuint(prevCenter)
    // [5]: uint4(rawVertPos.xyz, PrimaryGeometryAndMatGen.w)
    g_Output[0] = inst.IdentityAndGeneration;
    g_Output[1] = inst.MaterialAndFlags;
    g_Output[2] = slice;
    g_Output[3] = asuint(worldCenter);
    g_Output[4] = asuint(prevCenter);
    g_Output[5] = uint4(rawVertPos, inst.PrimaryGeometryAndMatGen.w);
}
)HLSL";

    const char* kArenaDrawHLSL = R"HLSL(
struct VSInput {
    float3 Position : POSITION;
    float3 Normal   : NORMAL;
    float4 Tangent  : TANGENT;
    float2 TexCoord : TEXCOORD0;
    float4 Color    : COLOR;
};

struct VSOutput {
    float4 Position : SV_Position;
    float4 Color    : COLOR0;
};

VSOutput VSMain(VSInput input) {
    VSOutput o;
    o.Position = float4(input.Position.xy, 0.25, 1.0);
    o.Color = input.Color;
    return o;
}

float4 PSMain(VSOutput input) : SV_Target0 {
    return input.Color;
}
)HLSL";

    std::array<glm::vec4, 6> ExtractFrustumPlanesRH(const glm::mat4& vp) {
        const glm::mat4 t = glm::transpose(vp);
        std::array<glm::vec4, 6> planes = {{
            t[3] + t[0], // Left
            t[3] - t[0], // Right
            t[3] + t[1], // Bottom
            t[3] - t[1], // Top
            t[3] + t[2], // Near
            t[3] - t[2]  // Far
        }};
        for (auto& p : planes) {
            const float len = glm::length(glm::vec3(p));
            if (len > 1e-6f) p /= len;
        }
        return planes;
    }

    bool RunCPUTests() {
        JobSystem::Init(1);
        struct JobsGuard { ~JobsGuard() { ScriptHotReloadManager::Get().Shutdown(); JobSystem::Shutdown(); } } jobsGuard;

        // ---------------------------------------------------------------------
        // 1. Real Entity AABB Volume Bounds in SceneSpatialGrid::QueryFrustum
        //    (Pure CPU, zero RHIDevice init!)
        // ---------------------------------------------------------------------
        {
            auto scene = std::make_shared<Scene>();
            scene->OnRuntimeStart();

            // Camera at origin looking down -Z: frustum X/Y half-width at z=-15 is ~15 * tan(30) ~ 8.66
            PerspectiveCamera cam(60.0f, 1.0f, 0.5f, 40.0f);
            cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -10.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                              glm::vec3(0.0f));
            const auto planes = ExtractFrustumPlanesRH(cam.GetViewProjectionMatrix());
            const SpatialBounds enclosing{ glm::vec3(-40.0f, -40.0f, -45.0f), glm::vec3(40.0f, 40.0f, 1.0f) };

            const glm::quat identityRot(1.0f, 0.0f, 0.0f, 0.0f);

            // Large scaled cube: center at x=12.0 is OUTSIDE frustum (~8.66 at z=-15),
            // but local [-0.5, 0.5] scaled by 10x -> [-5, +5], so X spans [7.0, 17.0] and INTERSECTS frustum!
            Entity largeSideCube = scene->CreateEntity("LargeSideCube");
            scene->SetLocalTransform(largeSideCube, { 12.0f, 0.0f, -15.0f }, identityRot, { 10.0f, 10.0f, 10.0f });
            largeSideCube.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";

            // Distant small cube completely outside frustum even with AABB
            Entity farOutsideCube = scene->CreateEntity("FarOutsideCube");
            scene->SetLocalTransform(farOutsideCube, { 30.0f, 0.0f, -15.0f }, identityRot, glm::vec3(1.0f));
            farOutsideCube.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";

            // Skeletal mesh entity whose center is outside frustum but Mesh BoundsMin/Max reach inside
            auto rig = std::make_shared<Skeleton>("SpatialBoundsRig");
            Bone b0{};
            b0.Name = "Root";
            b0.ParentID = -1;
            rig->AddBone(b0);
            rig->RebuildDerivedData();
            rig->ComputeInverseBindMatrices();
            SkeletalMeshData skData{};
            skData.Name = "WideSkelMesh";
            skData.SkeletonRef = rig;
            skData.MaterialSlots = { { "default", "Default", "" } };
            SkeletalVertex v0{}; v0.Position = { -6.0f, -1.0f, -1.0f }; v0.AddBoneData(0, 1.0f); v0.NormalizeWeights();
            SkeletalVertex v1{}; v1.Position = {  6.0f,  1.0f,  1.0f }; v1.AddBoneData(0, 1.0f); v1.NormalizeWeights();
            SkeletalVertex v2{}; v2.Position = {  0.0f,  1.0f,  1.0f }; v2.AddBoneData(0, 1.0f); v2.NormalizeWeights();
            skData.Vertices = { v0, v1, v2 };
            skData.Indices = { 0u, 1u, 2u };
            skData.Submeshes = { { 0u, 3u, 0u } };
            auto skelMesh = SkeletalMesh::Create(skData);
            IST_CHECK(skelMesh != nullptr, "Create CPU SkeletalMesh with wide local bounds");

            Entity wideSkin = scene->CreateEntity("WideSkin");
            scene->SetLocalTransform(wideSkin, { -13.0f, 0.0f, -15.0f }, identityRot, glm::vec3(1.0f));
            auto& skComp = wideSkin.AddComponent<SkeletalMeshComponent>();
            skComp.Mesh = skelMesh;

            scene->ExecuteFixedTick(Timestep(1.0f / 60.0f));

            const SpatialBounds cubeBounds = scene->ComputeEntityWorldBounds(largeSideCube);
            IST_CHECK(cubeBounds.Min.x <= 7.01f && cubeBounds.Max.x >= 16.99f,
                      "ComputeEntityWorldBounds computes scaled builtin cube world AABB");

            std::vector<SpatialEntity> hits;
            scene->GetSpatialGrid().QueryFrustum(enclosing, planes, hits);
            auto containsEntity = [&](entt::entity h) {
                return std::any_of(hits.begin(), hits.end(), [&](const SpatialEntity& se) { return se.Handle == h; });
            };
            IST_CHECK(containsEntity(largeSideCube), "QueryFrustum includes scaled cube intersecting frustum via real AABB");
            IST_CHECK(containsEntity(wideSkin), "QueryFrustum includes skeletal entity intersecting frustum via local bounds");
            IST_CHECK(!containsEntity(farOutsideCube), "QueryFrustum rejects distant cube outside frustum");
            IST_CHECK(!RHIDevice::Get().IsNativeReady(), "CPU SpatialGrid test never initializes GPU/RHI");

            // Move largeSideCube out of frustum and verify spatial grid removes it from frustum results
            scene->SetLocalTransform(largeSideCube, { 35.0f, 0.0f, -15.0f }, identityRot, { 10.0f, 10.0f, 10.0f });
            scene->ExecuteFixedTick(Timestep(1.0f / 60.0f));
            scene->GetSpatialGrid().QueryFrustum(enclosing, planes, hits);
            IST_CHECK(!containsEntity(largeSideCube), "QueryFrustum rejects cube after transform moves AABB outside frustum");
        }

        // ---------------------------------------------------------------------
        // 2. RenderMeshInstance::PrevWorldTransform Extraction + Reorder + Reload
        // ---------------------------------------------------------------------
        {
            auto scene = std::make_shared<Scene>();
            scene->OnRuntimeStart();

            const glm::quat identityRot(1.0f, 0.0f, 0.0f, 0.0f);

            auto srcMesh = std::make_shared<KiteMeshSource>();
            srcMesh->Name = "ReloadableBox";
            srcMesh->Vertices = { { -0.5f, -0.5f, 0.0f }, { 0.5f, -0.5f, 0.0f }, { 0.0f, 0.5f, 0.0f } };
            srcMesh->Normals = { { 0, 0, 1 }, { 0, 0, 1 }, { 0, 0, 1 } };
            srcMesh->UVs = { { 0, 0 }, { 1, 0 }, { 0.5f, 1 } };
            srcMesh->Indices = { 0u, 1u, 2u };
            const uint64_t rev0 = MeshSourceRevision(*srcMesh);

            Entity parentMover = scene->CreateEntity("ParentMover");
            scene->SetLocalTransform(parentMover, { 1.0f, 0.0f, -5.0f }, identityRot, glm::vec3(1.0f));
            parentMover.AddComponent<MeshInstance3D>().Source = srcMesh;
            parentMover.GetComponent<MeshInstance3D>().TileScale = 7.0f;

            Entity childFollower = scene->CreateEntity("ChildFollower");
            scene->SetLocalTransform(childFollower, { 0.5f, 0.0f, 0.0f }, identityRot, glm::vec3(1.0f));
            childFollower.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
            childFollower.SetParent(parentMover, false);

            Entity ephemeral = scene->CreateEntity("EphemeralEntity");
            scene->SetLocalTransform(ephemeral, { -2.0f, 0.0f, -5.0f }, identityRot, glm::vec3(1.0f));
            ephemeral.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";

            scene->ExecuteFixedTick(Timestep(1.0f / 60.0f));
            scene->SetLocalTransform(parentMover, { 4.0f, 0.0f, -5.0f }, identityRot, glm::vec3(1.0f));
            scene->ExecuteFixedTick(Timestep(1.0f / 60.0f));

            const RenderWorld w1 = ExtractRenderWorld(*scene);
            IST_CHECK(w1.ErrorMessage.empty(), "ExtractRenderWorld succeeds cleanly on CPU");

            auto findByUUID = [](const RenderWorld& rw, UUID uid) -> const RenderMeshInstance* {
                for (const auto& m : rw.Meshes) {
                    if (m.StableUUID == uid) return &m;
                }
                return nullptr;
            };
            const RenderMeshInstance* pInst = findByUUID(w1, parentMover.GetUUID());
            const RenderMeshInstance* cInst = findByUUID(w1, childFollower.GetUUID());
            IST_CHECK(pInst && pInst->HasMotionHistory, "Moving mesh extracts HasMotionHistory == true");
            IST_CHECK(std::abs(pInst->PrevWorldTransform[3][0] - 1.0f) < 1e-4f &&
                      std::abs(pInst->WorldTransform[3][0] - 4.0f) < 1e-4f,
                      "PrevWorldTransform preserves t-1 position while WorldTransform has current position");
            IST_CHECK(std::abs(pInst->Material.TileScale.x - 7.0f) < 1e-4f,
                      "Material mapping preserved alongside motion extraction");
            IST_CHECK(cInst && cInst->HasMotionHistory &&
                      std::abs(cInst->PrevWorldTransform[3][0] - 1.5f) < 1e-4f &&
                      std::abs(cInst->WorldTransform[3][0] - 4.5f) < 1e-4f,
                      "Hierarchical child static mesh inherits parent PrevWorldTransform motion");

            // Destroy ephemeral & spawn a new entity to shift registry slots, plus modify MeshSource revision
            scene->DestroyEntity(ephemeral);
            Entity spawned = scene->CreateEntity("SpawnedLater");
            scene->SetLocalTransform(spawned, { -3.0f, 2.0f, -5.0f }, identityRot, glm::vec3(1.0f));
            spawned.AddComponent<MeshInstance3D>().AssetPath = "builtin://sphere";

            auto reloadedSrc = std::make_shared<KiteMeshSource>(*srcMesh);
            reloadedSrc->Vertices[2].y = 1.25f;
            parentMover.GetComponent<MeshInstance3D>().Source = reloadedSrc;
            IST_CHECK(MeshSourceRevision(*reloadedSrc) != rev0, "Asset reload changes MeshSourceRevision");

            scene->SetLocalTransform(parentMover, { 6.0f, 0.0f, -5.0f }, identityRot, glm::vec3(1.0f));
            scene->ExecuteFixedTick(Timestep(1.0f / 60.0f));
            const RenderWorld w2 = ExtractRenderWorld(*scene);
            const RenderMeshInstance* pInst2 = findByUUID(w2, parentMover.GetUUID());
            IST_CHECK(pInst2 && pInst2->HasMotionHistory &&
                      std::abs(pInst2->PrevWorldTransform[3][0] - 4.0f) < 1e-4f &&
                      std::abs(pInst2->WorldTransform[3][0] - 6.0f) < 1e-4f &&
                      pInst2->Source == reloadedSrc,
                      "Identity, motion history, and reloaded source survive spawn/despawn reorder");
        }

        std::cout << "[GPUInstanceStream] CPU PASS\n";
        return true;
    }

    template <typename T>
    bool ReadbackBuffer(RHIBuffer& src, std::vector<T>& outData) {
        auto& device = RHIDevice::Get();
        const uint64_t bytes = src.GetSize();
        if (bytes == 0 || (bytes % sizeof(T)) != 0) return false;

        RHIBufferDesc rbDesc{};
        rbDesc.Size = bytes;
        rbDesc.Usage = RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "GPUInstanceStreamReadback";
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
        cmd.CopyBuffer(*rb.GetNative(), 0ull, *src.GetNative(), 0ull, bytes);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outData.resize(static_cast<size_t>(bytes / sizeof(T)));
        std::memcpy(outData.data(), mapped, static_cast<size_t>(bytes));
        rb.Unmap();
        return true;
    }

    std::vector<uint8_t> ReadbackRGBA8(RHITexture& tex) {
        auto& device = RHIDevice::Get();
        const uint32_t w = tex.GetWidth(), h = tex.GetHeight();
        const uint32_t rawRow = w * 4u;
        const uint32_t align = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = (rawRow + align - 1u) & ~(align - 1u);
        RHIBufferDesc desc{};
        desc.Size = static_cast<uint64_t>(rowPitch) * h;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(desc) || !cmd.Init() || !cmd.Begin()) return {};
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<uint16_t>(w);
        region.height = static_cast<uint16_t>(h);
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return {};
        std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4u);
        for (uint32_t y = 0; y < h; ++y) {
            std::memcpy(out.data() + static_cast<size_t>(y) * rawRow, mapped + static_cast<size_t>(y) * rowPitch, rawRow);
        }
        rb.Unmap();
        return out;
    }

    std::shared_ptr<RHIMesh> MakeColoredQuad2LODMesh(const glm::vec4& color0,
                                                     float offsetX,
                                                     const char* name) {
        std::vector<RHIVertex3D> v0, v1;
        std::vector<uint32_t> i0, i1;
        auto pushQuad = [&](std::vector<RHIVertex3D>& verts, std::vector<uint32_t>& inds, float halfSize) {
            const glm::vec3 p[4] = {
                { offsetX - halfSize, -halfSize, 0.0f },
                { offsetX + halfSize, -halfSize, 0.0f },
                { offsetX + halfSize,  halfSize, 0.0f },
                { offsetX - halfSize,  halfSize, 0.0f }
            };
            for (int k = 0; k < 4; ++k) {
                RHIVertex3D v{};
                v.Position = p[k];
                v.Normal = { 0.0f, 0.0f, 1.0f };
                v.Tangent = { 1.0f, 0.0f, 0.0f, 1.0f };
                v.TexCoord = { (k == 1 || k == 2) ? 1.0f : 0.0f, (k >= 2) ? 1.0f : 0.0f };
                v.Color = color0;
                verts.push_back(v);
            }
            inds = { 0u, 1u, 2u, 0u, 2u, 3u };
        };
        pushQuad(v0, i0, 0.35f);
        pushQuad(v1, i1, 0.30f);

        auto mesh = std::make_shared<RHIMesh>();
        std::vector<RHIMeshLODLevelInput> lvls = {
            { v0, i0, 0.0f, 0.0f },
            { v1, i1, 0.05f, 0.025f }
        };
        if (!mesh->InitWithLODs(lvls, name)) return nullptr;
        return mesh;
    }

    bool RunGPUTests(RHIType backend) {
        JobSystem::Init(1);
        struct JobsGuard { ~JobsGuard() { ScriptHotReloadManager::Get().Shutdown(); JobSystem::Shutdown(); } } jobsGuard;

        auto& device = RHIDevice::Get();
        RHIDeviceDesc init{};
        init.PreferredBackend = backend;
        init.Headless = true;
        init.AllowFallback = false;
        init.EnableNRIValidation = true;
        init.EnableValidation = RHIDevice::IsGraphicsAPIValidationAvailable(backend);
        IST_CHECK(device.Init(init) && device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                  "Initialize strict physical RHI device");
        struct DeviceGuard { ~DeviceGuard() { RHIDevice::Get().WaitIdle(); RHIDevice::Get().Shutdown(); } } deviceGuard;

        const uint64_t initialValidationErrors = GetRHIValidationErrorCount();

        // ---------------------------------------------------------------------
        // 1. DXIL / SPIR-V Reflection & Compute Readback Parity (GPUInstanceData + UnifiedGeometryArena)
        // ---------------------------------------------------------------------
        {
            auto& compiler = RHIShaderCompiler::Get();
            IST_CHECK(compiler.Init(), "Initialize RHIShaderCompiler");
            const RHIShaderFormat fmt = (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;

            RHIShaderCompileDesc csDesc{};
            csDesc.Source = kComputeReadbackHLSL;
            csDesc.EntryPoint = "CSMain";
            csDesc.Stage = RHIShaderStage::Compute;
            csDesc.Format = fmt;
            csDesc.ShaderModel = "6_0";
            csDesc.HLSLVersion = "2021";
            csDesc.IncludeDirs = { KITE_SHADER_DIR };
            const auto csRes = compiler.Compile(csDesc);
            if (!csRes.Success) {
                std::cerr << "Compute compile error: " << csRes.ErrorMessage << "\n";
                return false;
            }

            RHIShaderCompileDesc vsDesc{}, psDesc{};
            vsDesc.Source = kArenaDrawHLSL; vsDesc.EntryPoint = "VSMain"; vsDesc.Stage = RHIShaderStage::Vertex;
            vsDesc.Format = fmt; vsDesc.ShaderModel = "6_0"; vsDesc.HLSLVersion = "2021";
            psDesc.Source = kArenaDrawHLSL; psDesc.EntryPoint = "PSMain"; psDesc.Stage = RHIShaderStage::Fragment;
            psDesc.Format = fmt; psDesc.ShaderModel = "6_0"; psDesc.HLSLVersion = "2021";
            const auto vsRes = compiler.Compile(vsDesc);
            const auto psRes = compiler.Compile(psDesc);
            IST_CHECK(vsRes.Success && psRes.Success, "Compile arena draw shaders");

            RHIPipelineLayout computeLayout;
            {
                nri::RootConstantDesc rc{ 0u, 16u, nri::StageBits::COMPUTE_SHADER };
                nri::DescriptorRangeDesc space8Ranges[2]{};
                space8Ranges[0] = { 0u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER };
                space8Ranges[1] = { 1u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER };
                nri::DescriptorRangeDesc space2Range{ 0u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, nri::StageBits::COMPUTE_SHADER };

                nri::DescriptorSetDesc sets[2]{};
                sets[0] = { 2u, &space2Range, 1u };
                sets[1] = { 8u, space8Ranges, 2u };

                nri::PipelineLayoutDesc pl{};
                pl.rootRegisterSpace = 0u;
                pl.rootConstants = &rc;
                pl.rootConstantNum = 1u;
                pl.descriptorSets = sets;
                pl.descriptorSetNum = 2u;
                pl.shaderStages = nri::StageBits::COMPUTE_SHADER;
                IST_CHECK(computeLayout.Init(pl), "Init compute layout with space2 + space8");
            }
            nri::Pipeline* computePSO = RHIPipelineCache::Get().GetOrCreateComputePipeline({ &computeLayout, csRes.Bytecode });
            IST_CHECK(computePSO != nullptr, "Create compute readback PSO");

            UnifiedGeometryArena arena;
            IST_CHECK(arena.Init({ 4096ull, 256ull * 1024ull, "TestArena" }), "Initialize UnifiedGeometryArena");
            GPUInstanceStream stream;
            IST_CHECK(stream.Init({ 16u, 3u, 6u, false, "TestInstanceStream" }), "Initialize GPUInstanceStream");

            auto meshA = MakeColoredQuad2LODMesh({ 1.0f, 0.1f, 0.1f, 1.0f }, -0.45f, "QuadA");
            auto meshB = MakeColoredQuad2LODMesh({ 0.1f, 1.0f, 0.2f, 1.0f },  0.45f, "QuadB");
            IST_CHECK(meshA && meshB, "Create two 2-LOD colored quad meshes");

            RHIMaterialDesc matDesc{};
            matDesc.CullMode = CullMode::None;
            matDesc.SurfaceType = SurfaceType::Cutout;
            auto matA = std::make_shared<RHIMaterial>(matDesc);
            auto matB = std::make_shared<RHIMaterial>(matDesc);

            RenderWorld world{};
            RenderMeshInstance instA{};
            instA.EntityID = 101u;
            instA.StableUUID = UUID(0x1122334455667788ull);
            instA.NativeView = meshA->CaptureView();
            instA.WorldTransform = glm::translate(glm::mat4(1.0f), { 3.0f, 4.0f, -5.0f });
            instA.PrevWorldTransform = glm::translate(glm::mat4(1.0f), { 1.0f, 2.0f, -5.0f });
            instA.HasMotionHistory = true;
            instA.CastsShadows = true;
            instA.Material.RHIMaterialAsset = matA;

            RenderMeshInstance instB{};
            instB.EntityID = 202u;
            instB.StableUUID = UUID(0xAABBCCDD11223344ull);
            instB.NativeView = meshB->CaptureView();
            instB.WorldTransform = glm::translate(glm::mat4(1.0f), { -2.0f, 5.0f, -8.0f });
            instB.PrevWorldTransform = instB.WorldTransform;
            instB.HasMotionHistory = false;
            instB.Material.RHIMaterialAsset = matB;

            world.Meshes = { instA, instB };

            // Upload into arena & stream slice, then exercise CopyBuffer growth from 4096 bytes
            const auto slice = stream.BeginUploadSlice(world, &arena, nullptr, nullptr);
            IST_CHECK(slice.Valid && slice.InstanceCount == 2u && slice.Buffer != nullptr,
                      "BeginUploadSlice packs both instances & admits both meshes into UnifiedGeometryArena");
            const std::vector<uint32_t> growthPayload(1024u, 0xCAFEBABEu);
            uint64_t growthOffset = 0ull;
            IST_CHECK(arena.SuballocateAndUploadRaw(growthPayload.data(),
                                                    static_cast<uint64_t>(growthPayload.size()) * sizeof(uint32_t),
                                                    growthOffset,
                                                    nullptr),
                      "SuballocateAndUploadRaw triggers CopyBuffer arena growth");
            const auto arenaStats = arena.GetStats();
            IST_CHECK(arenaStats.LiveMeshCount == 2u && arenaStats.GrowthCount >= 1u,
                      "UnifiedGeometryArena automatically grows via CopyBuffer while retaining admitted meshes");

            // Dispatch compute shader inspecting instance 1 (meshB, nonzero BaseVertex & BaseIndex, LOD 1)
            RHIBuffer outputBuf;
            IST_CHECK(outputBuf.Init(RHIBufferDesc::Structured(6u, sizeof(glm::uvec4), true, RHIMemoryLocation::Device, "ReadbackOut")),
                      "Create compute output buffer");

            RHIDescriptorPool pool;
            IST_CHECK(pool.Init(), "Init descriptor pool");
            nri::DescriptorSet* set2 = pool.AllocateDescriptorSet(computeLayout, 0u);
            nri::DescriptorSet* set8 = pool.AllocateDescriptorSet(computeLayout, 1u);
            IST_CHECK(set8 && set2, "Allocate space2 and space8 descriptor sets");
            IST_CHECK(pool.UpdateStructuredBuffer(set8, 0u, 0u, slice.Buffer->GetSRV()) &&
                      pool.UpdateStructuredBuffer(set8, 1u, 0u, arena.GetSRV()) &&
                      pool.UpdateStructuredBuffer(set2, 0u, 0u, outputBuf.GetUAV()),
                      "Bind GPUInstanceStream SRV (t0, space8), UnifiedGeometryArena SRV (t1, space8), and output UAV");

            RHICommandBuffer cmd;
            IST_CHECK(cmd.Init() && cmd.Begin(), "Begin compute parity command buffer");
            {
                RenderGraph graph;
                graph.AddPass("ComputeParity", {});
                IST_CHECK(M23GraphContract::DeclareBufferRole(
                              graph, "ComputeParity", M23GraphContract::M23GraphResourceRole::InstanceStream,
                              slice.BufferLease, RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
                          arena.DeclareRead(graph, "ComputeParity") &&
                          graph.DeclareBuffer("ComputeParity", outputBuf.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false),
                          "Declare space8 & output resources in RenderGraph");
                IST_CHECK(graph.Compile(true) && graph.BeginPass("ComputeParity", cmd), "Compile & begin ComputeParity pass");

                cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, computeLayout);
                cmd.SetPipeline(computePSO);
                pool.Bind(cmd.GetNative());
                RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, set2, nri::BindPoint::COMPUTE);
                RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, set8, nri::BindPoint::COMPUTE);
                const std::array<uint32_t, 4> push = { 1u, 1u, 0u, 0u }; // Instance 1 (instB), LOD 1
                cmd.SetRootConstants(0u, push.data(), sizeof(push), nri::BindPoint::COMPUTE);
                cmd.Dispatch(1u, 1u, 1u);
                graph.EndRecording();
            }
            IST_CHECK(cmd.End() && cmd.Submit(), "Submit compute parity dispatch");
            stream.CommitSlice(slice, device.GetLastSubmittedToken());
            IST_CHECK(device.WaitIdle(), "WaitIdle after compute parity dispatch");

            std::vector<glm::uvec4> gpuWords;
            IST_CHECK(ReadbackBuffer(outputBuf, gpuWords) && gpuWords.size() == 6u, "Readback compute parity buffer");
            IST_CHECK(gpuWords[0].x == instB.EntityID &&
                      gpuWords[0].y == 0x11223344u &&
                      gpuWords[0].z == 0xAABBCCDDu,
                      "GPU shader readback matches EntityID & 64-bit UUID");
            IST_CHECK((gpuWords[1].z & kGPUInstanceFlagCutout) != 0u &&
                      (gpuWords[1].z & kGPUInstanceFlagTwoSided) != 0u,
                      "GPU shader readback matches material Cutout & TwoSided flags");
            const ArenaGeometryHandle hB = arena.AdmitMeshView(instB.NativeView);
            const auto& sliceB1 = instB.NativeView->GetLODSlice(1u);
            IST_CHECK(gpuWords[2].x == hB.BaseIndex + sliceB1.IndexOffset &&
                      gpuWords[2].y == sliceB1.IndexCount &&
                      static_cast<int32_t>(gpuWords[2].z) == hB.BaseVertex + static_cast<int32_t>(sliceB1.VertexOffset) &&
                      hB.BaseVertex > 0 && hB.BaseIndex > 0u,
                      "GPU shader readback matches nonzero BaseVertex & BaseIndex of LOD1 in UnifiedGeometryArena");

            auto uvecToVec4 = [](const glm::uvec4& u) {
                glm::vec4 v{};
                std::memcpy(&v, &u, sizeof(v));
                return v;
            };
            const glm::vec4 gpuWorldCenter = uvecToVec4(gpuWords[3]);
            IST_CHECK(std::abs(gpuWorldCenter.x - (-2.0f)) < 1e-4f &&
                      std::abs(gpuWorldCenter.y - 5.0f) < 1e-4f &&
                      std::abs(gpuWorldCenter.z - (-8.0f)) < 1e-4f,
                      "GPU transform readback matches WorldTransform translation");

            // -----------------------------------------------------------------
            // 2. Indexed Rendering Directly From Single UnifiedGeometryArena Binding
            // -----------------------------------------------------------------
            RHIPipelineLayout gfxLayout;
            {
                nri::PipelineLayoutDesc pl{};
                pl.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
                IST_CHECK(gfxLayout.Init(pl), "Init simple arena draw layout");
            }
            RHIGraphicsPipelineDesc gDesc{};
            gDesc.Layout = &gfxLayout;
            gDesc.Shaders = { vsRes.Bytecode, psRes.Bytecode };
            gDesc.Rasterizer.CullMode = nri::CullMode::NONE;
            gDesc.DepthStencil.DepthTestEnable = false;
            gDesc.DepthStencil.DepthWriteEnable = false;
            gDesc.DepthStencil.DepthStencilFormat = nri::Format::UNKNOWN;
            gDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
            gDesc.ColorAttachmentFormats = { nri::Format::RGBA8_UNORM };
            gDesc.VertexInput.Streams = {
                { 0u, static_cast<uint16_t>(sizeof(RHIVertex3D)), nri::VertexStreamStepRate::PER_VERTEX }
            };
            gDesc.VertexInput.Attributes = {
                { "POSITION", 0u, 0u, static_cast<uint32_t>(offsetof(RHIVertex3D, Position)), nri::Format::RGB32_SFLOAT,  0u },
                { "NORMAL",   0u, 1u, static_cast<uint32_t>(offsetof(RHIVertex3D, Normal)),   nri::Format::RGB32_SFLOAT,  0u },
                { "TANGENT",  0u, 2u, static_cast<uint32_t>(offsetof(RHIVertex3D, Tangent)),  nri::Format::RGBA32_SFLOAT, 0u },
                { "TEXCOORD", 0u, 3u, static_cast<uint32_t>(offsetof(RHIVertex3D, TexCoord)), nri::Format::RG32_SFLOAT,   0u },
                { "COLOR",    0u, 4u, static_cast<uint32_t>(offsetof(RHIVertex3D, Color)),    nri::Format::RGBA32_SFLOAT, 0u }
            };
            nri::Pipeline* gfxPSO = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gDesc);
            IST_CHECK(gfxPSO != nullptr, "Create canonical RHIVertex3D graphics PSO");

            RHITexture rt;
            IST_CHECK(rt.Init(RHITextureDesc::RenderTarget2D(64u, 64u, RHITextureFormat::RGBA8_UNORM, "ArenaDrawRT")),
                      "Init 64x64 RGBA8 target");

            const ArenaGeometryHandle hA = arena.AdmitMeshView(instA.NativeView);
            const auto& slA0 = instA.NativeView->GetLODSlice(0u);

            IST_CHECK(cmd.Reset() && cmd.Begin(), "Begin arena draw command buffer");
            {
                RenderGraph graph;
                const auto rtRes = graph.Import("ArenaDrawRT", rt.GetNative(), false);
                graph.AddPass("ArenaDraw", {
                    { rtRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
                });
                IST_CHECK(arena.DeclareRead(graph, "ArenaDraw"), "Declare UnifiedGeometryArena read for ArenaDraw");
                IST_CHECK(graph.Compile(true) && graph.BeginPass("ArenaDraw", cmd), "Compile & begin ArenaDraw pass");

                nri::AttachmentDesc color{};
                color.descriptor = rt.GetRTV();
                color.loadOp = nri::LoadOp::CLEAR;
                color.storeOp = nri::StoreOp::STORE;
                color.clearValue.color.f = { 0.0f, 0.0f, 0.0f, 1.0f };
                nri::RenderingDesc rd{};
                rd.colors = &color;
                rd.colorNum = 1;
                cmd.BeginRendering(rd);
                cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, gfxLayout);
                cmd.SetPipeline(gfxPSO);
                cmd.SetViewport({ 0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f });
                cmd.SetScissor({ 0, 0, 64u, 64u });
                IST_CHECK(arena.BindVertexAndIndexBuffers(cmd), "Bind UnifiedGeometryArena as single VB + IB");
                // Draw mesh A (LOD 0) on left & mesh B (LOD 1, nonzero BaseVertex & BaseIndex) on right
                cmd.DrawIndexed(slA0.IndexCount, 1u, hA.BaseIndex + slA0.IndexOffset, hA.BaseVertex + static_cast<int32_t>(slA0.VertexOffset), 0u);
                cmd.DrawIndexed(sliceB1.IndexCount, 1u, hB.BaseIndex + sliceB1.IndexOffset, hB.BaseVertex + static_cast<int32_t>(sliceB1.VertexOffset), 0u);
                cmd.EndRendering();
                graph.EndRecording();
            }
            IST_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Submit & wait ArenaDraw");

            const std::vector<uint8_t> pixels = ReadbackRGBA8(rt);
            IST_CHECK(pixels.size() == 64u * 64u * 4u, "Readback ArenaDraw pixels");
            // Left quad center (-0.45 -> x ~ 17, y=32) should be red; right quad (+0.45 -> x ~ 46, y=32) green!
            const size_t leftIdx = (32u * 64u + 17u) * 4u;
            const size_t rightIdx = (32u * 64u + 46u) * 4u;
            IST_CHECK(pixels[leftIdx] > 200u && pixels[leftIdx + 1u] < 50u,
                      "Left quad drawn from UnifiedGeometryArena LOD0 produces red");
            IST_CHECK(pixels[rightIdx + 1u] > 200u && pixels[rightIdx] < 50u,
                      "Right quad drawn from UnifiedGeometryArena nonzero BaseVertex+BaseIndex LOD1 produces green");
        }

        // ---------------------------------------------------------------------
        // 3. C23-04.2: Overlapping Views, Ring Exhaustion, Failed Submission Retention & Device Reset
        // ---------------------------------------------------------------------
        {
            GPUInstanceStream ring;
            IST_CHECK(ring.Init({ 4u, 2u, 2u, false, "TightLifecycleRing" }), "Initialize 2-slot tight stream ring");
            UnifiedGeometryArena arena;
            IST_CHECK(arena.Init({ 4096ull, 64ull * 1024ull, "LifecycleArena" }), "Initialize lifecycle arena");

            auto retainedMesh = MakeColoredQuad2LODMesh({ 0.4f, 0.6f, 1.0f, 1.0f }, 0.0f, "RetainedMesh");
            auto retainedMat = std::make_shared<RHIMaterial>(RHIMaterialDesc{});
            std::weak_ptr<const RHIMeshView> weakView;
            std::weak_ptr<const RHIMaterial> weakMat = retainedMat;

            GPUInstanceStreamSlice sliceA{}, sliceB{};
            {
                auto viewPtr = retainedMesh->CaptureView();
                weakView = viewPtr;
                RenderWorld wA{};
                RenderMeshInstance inst{};
                inst.EntityID = 1u;
                inst.NativeView = viewPtr;
                inst.Material.RHIMaterialAsset = retainedMat;
                wA.Meshes = { inst };

                // Overlapping recording slices for two views simultaneously
                sliceA = ring.BeginUploadSlice(wA, &arena);
                sliceB = ring.BeginUploadSlice(wA, &arena);
                IST_CHECK(sliceA.Valid && sliceB.Valid && sliceA.SlotIndex != sliceB.SlotIndex,
                          "Overlapping views receive distinct ring slots without aliasing");

                // Force ring exhaustion with both slots actively recording (MaxSlots == 2)
                const GPUInstanceStreamSlice exhausted = ring.BeginUploadSlice(wA, &arena);
                IST_CHECK(!exhausted.Valid && exhausted.Diagnostic.find("INSTANCE_STREAM_RING_EXHAUSTED") != std::string::npos,
                          "Ring exhaustion fails deterministically with INSTANCE_STREAM_RING_EXHAUSTED diagnostic");

                // Drop caller references while sliceA & sliceB retain them!
                viewPtr.reset();
                retainedMesh.reset();
                retainedMat.reset();
            }

            IST_CHECK(!weakView.expired() && !weakMat.expired(),
                      "Stream slices retain geometry & material generations after caller drops ownership");

            // Commit sliceA with a real GPU submission and abandon sliceB without losing sliceA retentions
            RHICommandBuffer cmdA;
            IST_CHECK(cmdA.Init() && cmdA.Begin() && cmdA.End() && cmdA.Submit(), "Submit trivial command buffer for sliceA");
            ring.CommitSlice(sliceA, device.GetLastSubmittedToken());
            ring.AbandonSlice(sliceB, "simulated_record_failure");

            IST_CHECK(ring.GetStats().AbandonedSliceCount == 1ull, "AbandonSlice records abandoned slice diagnostic");
            IST_CHECK(!weakView.expired() && !weakMat.expired(),
                      "Abandoning unsubmitted sliceB preserves in-flight sliceA retained generations");

            IST_CHECK(device.WaitIdle(), "WaitIdle for sliceA completion");
            ring.ReclaimCompletedSlices();
            arena.ReclaimCompletedAllocations();
            IST_CHECK(weakView.expired() && weakMat.expired(),
                      "Completed slice reclamation releases retained geometry & material generations");

            // Device Reset recovery across epoch transition
            device.Shutdown();
            const uint64_t nextEpochExpected = 2ull;
            (void)nextEpochExpected;
            IST_CHECK(device.Init(init), "Re-initialize RHI device after simulated device reset");
            auto newMesh = MakeColoredQuad2LODMesh({ 1.0f, 1.0f, 1.0f, 1.0f }, 0.0f, "PostResetMesh");
            RenderWorld postResetWorld{};
            RenderMeshInstance prInst{};
            prInst.EntityID = 9u;
            prInst.NativeView = newMesh->CaptureView();
            postResetWorld.Meshes = { prInst };

            const auto postSlice = ring.BeginUploadSlice(postResetWorld, &arena);
            IST_CHECK(postSlice.Valid && arena.GetStats().DeviceResetCount >= 1u && ring.GetStats().DeviceResetCount >= 1u,
                      "UnifiedGeometryArena & GPUInstanceStream recover cleanly across device epoch reset");
            ring.AbandonSlice(postSlice, "cleanup");
        }

        IST_CHECK(GetRHIValidationErrorCount() == initialValidationErrors,
                  "Zero new RHI validation errors across GPUInstanceStream GPU tests");
        std::cout << "[GPUInstanceStream] " << RHITypeToString(backend) << " PASS\n";
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    const std::string mode = (argc > 1 && argv[1]) ? argv[1] : "cpu";
    if (mode == "cpu") {
        return RunCPUTests() ? 0 : 1;
    }
    if (mode == "vulkan" || mode == "vk") {
        return RunGPUTests(Kite::RHI::RHIType::Vulkan) ? 0 : 1;
    }
    if (mode == "dx12" || mode == "d3d12") {
        return RunGPUTests(Kite::RHI::RHIType::Direct3D12) ? 0 : 1;
    }
    std::cerr << "Unknown mode: " << mode << " (expected cpu | dx12 | vulkan)\n";
    return 1;
}
