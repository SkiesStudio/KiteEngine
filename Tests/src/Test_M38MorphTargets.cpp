#include "Test_MinimalRenderSettings.hpp"

#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AnimationStateMachine.hpp>
#include <Kite/Animator.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/Components.hpp>
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RHIObjectPicker.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalMeshImporter.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/SkeletalMorphTargets.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMorphDeltaArena.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

    using namespace Kite;

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    struct ScopedTempDir {
        std::filesystem::path Path;
        explicit ScopedTempDir(const char* name) {
            Path = std::filesystem::temp_directory_path() / name;
            std::error_code ec;
            std::filesystem::remove_all(Path, ec);
            std::filesystem::create_directories(Path, ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Path, ec);
        }
    };

    struct ScopedSceneRenderer {
        RHI::RHIDevice* Dev = nullptr;
        RHISceneRenderer Ren;
        ~ScopedSceneRenderer() {
            if (Dev) (void)Dev->WaitIdle();
            Ren.Shutdown();
        }
    };

    RenderPackedBoneMatrix3x4 PackMat3x4(const glm::mat4& m) {
        RenderPackedBoneMatrix3x4 out{};
        out.Row0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
        out.Row1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
        out.Row2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
        return out;
    }

    RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using RHI::RHIResourceLayout;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:         return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:   return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:          return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE:  return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:              return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:         return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT:                  return RHIResourceLayout::Present;
            default:                                    return RHIResourceLayout::ColorAttachment;
        }
    }

    template<typename PixelT>
    bool ReadbackTexture(RHI::RHIDevice& device,
                         const RHI::RHITexture& tex,
                         RHI::RHIResourceLayout fallbackLayout,
                         std::vector<PixelT>& outPixels) {
        if (!tex.IsValid() || !device.WaitIdle()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint64_t rowPitch = static_cast<uint64_t>(w) * sizeof(PixelT);
        const uint64_t bytes = rowPitch * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc bd{};
        bd.Size = bytes;
        bd.Usage = RHI::RHIBufferUsage::None;
        bd.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        bd.DebugName = "M38TexReadback";
        if (!rb.Init(bd)) return false;

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : fallbackLayout;

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (curLayout != RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = static_cast<uint32_t>(rowPitch);
        dl.slicePitch = static_cast<uint32_t>(bytes);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        if (curLayout != RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, curLayout);
        }
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        std::memcpy(outPixels.data(), mapped, static_cast<size_t>(bytes));
        rb.Unmap();
        return true;
    }

    template<typename T>
    void AppendBytes(std::vector<uint8_t>& dst, const T* data, size_t count) {
        const auto* raw = reinterpret_cast<const uint8_t*>(data);
        dst.insert(dst.end(), raw, raw + count * sizeof(T));
    }

    bool WriteEmbeddedMorphGltf(const std::filesystem::path& dir, std::filesystem::path& outGltfPath) {
        std::vector<uint8_t> bin;
        auto pushAligned = [&](const void* src, size_t bytes, size_t& outOffset) {
            while ((bin.size() & 3u) != 0u) bin.push_back(0u);
            outOffset = bin.size();
            const auto* p = reinterpret_cast<const uint8_t*>(src);
            bin.insert(bin.end(), p, p + bytes);
        };

        const std::array<glm::vec3, 4> pos = {{
            { -0.2f, 0.2f, 0.0f }, { 0.2f, 0.2f, 0.0f },
            {  0.2f, 0.6f, 0.0f }, { -0.2f, 0.6f, 0.0f }
        }};
        const std::array<glm::vec3, 4> nrm = {{
            { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 1.0f },
            { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 1.0f }
        }};
        const std::array<glm::vec4, 4> tan = {{
            { 1.0f, 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f },
            { 1.0f, 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f }
        }};
        const std::array<glm::vec2, 4> uv = {{
            { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f }
        }};
        const std::array<uint16_t, 16> joints = {{
            0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0
        }};
        const std::array<glm::vec4, 4> weights = {{
            { 1.0f, 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 0.0f },
            { 1.0f, 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 0.0f }
        }};
        const std::array<uint16_t, 6> indices = { 0, 1, 2, 0, 2, 3 };

        const std::array<glm::vec3, 4> m0Pos = {{
            { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f },
            { 0.6f, 0.0f, 0.0f }, { 0.6f, 0.0f, 0.0f }
        }};
        const std::array<glm::vec3, 4> m0Nrm = {{
            { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.25f, -0.05f }, { 0.0f, 0.25f, -0.05f }
        }};
        const std::array<glm::vec3, 4> m0Tan = {{
            { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f },
            { 0.0f, 0.20f, 0.0f }, { 0.0f, 0.20f, 0.0f }
        }};
        const std::array<glm::vec3, 4> m1Pos = {{
            { 0.0f, 0.4f, 0.0f }, { 0.0f, 0.4f, 0.0f },
            { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }
        }};
        const std::array<glm::mat4, 2> ibm = {{ glm::mat4(1.0f), glm::mat4(1.0f) }};
        const std::array<float, 2> animTimes = { 0.0f, 1.0f };
        const std::array<float, 4> animWeights = { 0.0f, 0.0f, 0.8f, 0.4f };

        size_t oPos=0, oNrm=0, oTan=0, oUv=0, oJnt=0, oWgt=0, oIdx=0;
        size_t oM0P=0, oM0N=0, oM0T=0, oM1P=0, oIbm=0, oAt=0, oAw=0;
        pushAligned(pos.data(), sizeof(pos), oPos);
        pushAligned(nrm.data(), sizeof(nrm), oNrm);
        pushAligned(tan.data(), sizeof(tan), oTan);
        pushAligned(uv.data(), sizeof(uv), oUv);
        pushAligned(joints.data(), sizeof(joints), oJnt);
        pushAligned(weights.data(), sizeof(weights), oWgt);
        pushAligned(indices.data(), sizeof(indices), oIdx);
        pushAligned(m0Pos.data(), sizeof(m0Pos), oM0P);
        pushAligned(m0Nrm.data(), sizeof(m0Nrm), oM0N);
        pushAligned(m0Tan.data(), sizeof(m0Tan), oM0T);
        pushAligned(m1Pos.data(), sizeof(m1Pos), oM1P);
        pushAligned(ibm.data(), sizeof(ibm), oIbm);
        pushAligned(animTimes.data(), sizeof(animTimes), oAt);
        pushAligned(animWeights.data(), sizeof(animWeights), oAw);

        const std::filesystem::path binPath = dir / "morph_quad.bin";
        outGltfPath = dir / "morph_quad.gltf";
        {
            std::ofstream bf(binPath, std::ios::binary);
            if (!bf) return false;
            bf.write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
        }

        std::ostringstream g;
        g << "{\n"
          << "  \"asset\": { \"version\": \"2.0\" },\n"
          << "  \"buffers\": [{ \"uri\": \"morph_quad.bin\", \"byteLength\": " << bin.size() << " }],\n"
          << "  \"bufferViews\": [\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oPos << ", \"byteLength\": " << sizeof(pos) << " },\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oNrm << ", \"byteLength\": " << sizeof(nrm) << " },\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oTan << ", \"byteLength\": " << sizeof(tan) << " },\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oUv  << ", \"byteLength\": " << sizeof(uv)  << " },\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oJnt << ", \"byteLength\": " << sizeof(joints) << " },\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oWgt << ", \"byteLength\": " << sizeof(weights) << " },\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oIdx << ", \"byteLength\": " << sizeof(indices) << " },\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oM0P << ", \"byteLength\": " << sizeof(m0Pos) << " },\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oM0N << ", \"byteLength\": " << sizeof(m0Nrm) << " },\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oM0T << ", \"byteLength\": " << sizeof(m0Tan) << " },\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oM1P << ", \"byteLength\": " << sizeof(m1Pos) << " },\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oIbm << ", \"byteLength\": " << sizeof(ibm) << " },\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oAt  << ", \"byteLength\": " << sizeof(animTimes) << " },\n"
          << "    { \"buffer\": 0, \"byteOffset\": " << oAw  << ", \"byteLength\": " << sizeof(animWeights) << " }\n"
          << "  ],\n"
          << "  \"accessors\": [\n"
          << "    { \"bufferView\": 0, \"componentType\": 5126, \"count\": 4, \"type\": \"VEC3\", \"min\": [-0.2,0.2,0], \"max\": [0.2,0.6,0] },\n"
          << "    { \"bufferView\": 1, \"componentType\": 5126, \"count\": 4, \"type\": \"VEC3\" },\n"
          << "    { \"bufferView\": 2, \"componentType\": 5126, \"count\": 4, \"type\": \"VEC4\" },\n"
          << "    { \"bufferView\": 3, \"componentType\": 5126, \"count\": 4, \"type\": \"VEC2\" },\n"
          << "    { \"bufferView\": 4, \"componentType\": 5123, \"count\": 4, \"type\": \"VEC4\" },\n"
          << "    { \"bufferView\": 5, \"componentType\": 5126, \"count\": 4, \"type\": \"VEC4\" },\n"
          << "    { \"bufferView\": 6, \"componentType\": 5123, \"count\": 6, \"type\": \"SCALAR\" },\n"
          << "    { \"bufferView\": 7, \"componentType\": 5126, \"count\": 4, \"type\": \"VEC3\", \"min\": [0,0,0], \"max\": [0.6,0,0] },\n"
          << "    { \"bufferView\": 8, \"componentType\": 5126, \"count\": 4, \"type\": \"VEC3\" },\n"
          << "    { \"bufferView\": 9, \"componentType\": 5126, \"count\": 4, \"type\": \"VEC3\" },\n"
          << "    { \"bufferView\": 10, \"componentType\": 5126, \"count\": 4, \"type\": \"VEC3\", \"min\": [0,0,0], \"max\": [0,0.4,0] },\n"
          << "    { \"bufferView\": 11, \"componentType\": 5126, \"count\": 2, \"type\": \"MAT4\" },\n"
          << "    { \"bufferView\": 12, \"componentType\": 5126, \"count\": 2, \"type\": \"SCALAR\", \"min\": [0], \"max\": [1] },\n"
          << "    { \"bufferView\": 13, \"componentType\": 5126, \"count\": 4, \"type\": \"SCALAR\" }\n"
          << "  ],\n"
          << "  \"meshes\": [{\n"
          << "    \"name\": \"MorphQuad\",\n"
          << "    \"weights\": [0.25, 0.0],\n"
          << "    \"extras\": { \"targetNames\": [\"Smile\", \"Blink\"] },\n"
          << "    \"primitives\": [{\n"
          << "      \"attributes\": { \"POSITION\": 0, \"NORMAL\": 1, \"TANGENT\": 2, \"TEXCOORD_0\": 3, \"JOINTS_0\": 4, \"WEIGHTS_0\": 5 },\n"
          << "      \"indices\": 6,\n"
          << "      \"targets\": [\n"
          << "        { \"POSITION\": 7, \"NORMAL\": 8, \"TANGENT\": 9 },\n"
          << "        { \"POSITION\": 10 }\n"
          << "      ]\n"
          << "    }]\n"
          << "  }],\n"
          << "  \"nodes\": [\n"
          << "    { \"name\": \"QuadNode\", \"mesh\": 0, \"skin\": 0 },\n"
          << "    { \"name\": \"RootBone\", \"children\": [2] },\n"
          << "    { \"name\": \"ChildBone\" }\n"
          << "  ],\n"
          << "  \"skins\": [{ \"inverseBindMatrices\": 11, \"joints\": [1, 2], \"skeleton\": 1 }],\n"
          << "  \"animations\": [{\n"
          << "    \"name\": \"FacialClip\",\n"
          << "    \"samplers\": [{ \"input\": 12, \"output\": 13, \"interpolation\": \"LINEAR\" }],\n"
          << "    \"channels\": [{ \"sampler\": 0, \"target\": { \"node\": 0, \"path\": \"weights\" } }]\n"
          << "  }],\n"
          << "  \"scenes\": [{ \"nodes\": [0, 1] }],\n"
          << "  \"scene\": 0\n"
          << "}\n";
        std::ofstream gf(outGltfPath);
        if (!gf) return false;
        gf << g.str();
        return true;
    }

    struct MorphedRigBundle {
        std::shared_ptr<Skeleton> Rig;
        SkeletalMeshData MeshData;
        std::shared_ptr<const SkeletalMesh> PublishedMesh;
        std::shared_ptr<RHI::RHISkinnedMesh> NativeMesh;
        std::shared_ptr<const RHI::RHISkinnedMeshView> NativeView;
    };

    bool BuildClusteredMorphBundle(RHI::RHIDevice& device, MorphedRigBundle& out) {
        out.Rig = std::make_shared<Skeleton>("M38TestRig");
        Bone b0{}; b0.Name = "Root"; b0.ParentID = -1; b0.LocalTransform = glm::mat4(1.0f); b0.InverseBindMatrix = glm::mat4(1.0f);
        Bone b1{}; b1.Name = "Tip";  b1.ParentID = 0;  b1.LocalTransform = glm::mat4(1.0f); b1.InverseBindMatrix = glm::mat4(1.0f);
        out.Rig->AddBone(b0);
        out.Rig->AddBone(b1);
        out.Rig->RebuildDerivedData();

        SkeletalMeshData& md = out.MeshData;
        md.Name = "M38MorphQuad";
        md.SkeletonRef = out.Rig;
        const std::array<glm::vec3, 4> corners = {{
            { -0.45f, 0.05f, 0.0f }, { -0.05f, 0.05f, 0.0f },
            { -0.05f, 0.65f, 0.0f }, { -0.45f, 0.65f, 0.0f }
        }};
        const std::array<glm::vec2, 4> uvs = {{
            { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f }
        }};
        for (int i = 0; i < 4; ++i) {
            SkeletalVertex v{};
            v.Position = corners[i];
            v.SetNormal({ 0.0f, 0.0f, 1.0f });
            v.SetTangent({ 1.0f, 0.0f, 0.0f, 1.0f });
            v.SetTexCoord(uvs[i]);
            v.SetJointIndices({ 0u, 0u, 0u, 0u });
            v.SetJointWeights({ 1.0f, 0.0f, 0.0f, 0.0f });
            md.Vertices.push_back(v);
        }
        md.Indices = { 0u, 1u, 2u, 0u, 2u, 3u };
        SkeletalSubmesh sm{};
        sm.MaterialSlot = 0u;
        sm.FirstIndex = 0u;
        sm.IndexCount = 6u;
        md.Submeshes.push_back(sm);
        SkeletalMaterialSlot ms{};
        ms.Id = "Mat0";
        ms.Name = "Mat0";
        md.MaterialSlots.push_back(ms);

        SkeletalMorphTargetInput t0;
        t0.Name = "PushX";
        for (uint32_t v = 0u; v < 4u; ++v) {
            t0.Deltas.push_back({ v, { 0.60f, 0.0f, 0.0f }, { 0.25f, 0.0f, 0.0f }, {}, true, false });
        }
        SkeletalMorphTargetInput t1;
        t1.Name = "PushY";
        for (uint32_t v = 0u; v < 4u; ++v) {
            t1.Deltas.push_back({ v, { 0.0f, 0.30f, 0.0f }, {}, {}, false, false });
        }
        auto morphData = std::make_shared<SkeletalMorphTargetData>();
        std::string morphDiag;
        const std::array<SkeletalMorphTargetInput, 2> tInputs = { t0, t1 };
        if (!SkeletalMorphTargetData::BuildFromSparseInput(4u, tInputs, md.Vertices, *morphData, &morphDiag)) {
            return Check(false, "BuildFromSparseInput failed: " + morphDiag);
        }
        md.MorphData = morphData;
        md.DeformationSupport = SkeletalDeformationSupport::MorphTargets;
        glm::vec3 sc(0.0f); float sr = 0.0f;
        SkeletalMeshLODBuilder::ComputeBounds(md.Vertices, md.BoundsMin, md.BoundsMax, sc, sr);

        const auto clusterRes = SkeletalClusterBuilder::Build(md);
        if (!clusterRes.ErrorMessage.empty() || clusterRes.Data.Clusters.empty()) {
            return Check(false, "SkeletalClusterBuilder::Build failed: " + clusterRes.ErrorMessage);
        }
        md.ClusterData = std::make_shared<SkeletalClusterData>(clusterRes.Data);

        std::string meshDiag;
        out.PublishedMesh = SkeletalMesh::Create(md, &meshDiag);
        if (!out.PublishedMesh) {
            return Check(false, "SkeletalMesh::Create failed: " + meshDiag);
        }

        std::vector<RHI::RHISkinnedVertex3D> rhiVerts(md.Vertices.size());
        std::memcpy(rhiVerts.data(), md.Vertices.data(), md.Vertices.size() * sizeof(RHI::RHISkinnedVertex3D));
        RHI::RHISkinnedSubmesh rSub{};
        rSub.IndexOffset = 0u;
        rSub.IndexCount = 6u;
        rSub.VertexOffset = 0u;
        rSub.VertexCount = 4u;
        rSub.BoundingMin = md.BoundsMin;
        rSub.BoundingMax = md.BoundsMax;

        out.NativeMesh = std::make_shared<RHI::RHISkinnedMesh>();
        if (!out.NativeMesh->Init(rhiVerts, md.Indices, { &rSub, 1u }, "M38Quad")) {
            return false;
        }
        std::vector<uint8_t> scluBlob;
        if (!SkeletalClusterBuilder::PackGPUBlob(*md.ClusterData, scluBlob) ||
            !out.NativeMesh->InitClusterMetadata(scluBlob, static_cast<uint32_t>(md.ClusterData->Clusters.size()))) {
            return false;
        }
        std::vector<RHI::RHIMorphCSRDelta> rhiDeltas(morphData->CSRDeltas.size());
        std::memcpy(rhiDeltas.data(), morphData->CSRDeltas.data(), morphData->CSRDeltas.size() * sizeof(RHI::RHIMorphCSRDelta));
        out.NativeMesh->SetMorphDeltas(rhiDeltas);
        out.NativeView = out.NativeMesh->CaptureView();
        (void)device;
        return out.NativeView != nullptr && out.NativeView->HasMorphDeltas();
    }

    bool TestGltfImportAndSKLGCooking() {
        ScopedTempDir dir("kite_m38_morph_gltf");
        std::filesystem::path gltfPath;
        if (!Check(WriteEmbeddedMorphGltf(dir.Path, gltfPath), "WriteEmbeddedMorphGltf failed")) {
            return false;
        }

        SkeletalMeshData md;
        std::shared_ptr<Skeleton> skel;
        std::vector<std::shared_ptr<AnimationClip>> clips;
        std::string diag;
        bool ok = true;
        ok &= Check(SkeletalMeshImporter::LoadGLTF(gltfPath, md, skel, clips, &diag),
                    "LoadGLTF failed: " + diag);
        ok &= Check(skel != nullptr, "glTF must yield skeleton");
        ok &= Check(md.DeformationSupport == SkeletalDeformationSupport::MorphTargets,
                    "glTF import must mark SkeletalDeformationSupport::MorphTargets");
        ok &= Check(md.MorphData != nullptr && md.MorphData->Targets.size() == 2u,
                    "glTF import must preserve 2 morph targets");
        if (!ok) return false;

        ok &= Check(md.MorphData->Validate(static_cast<uint32_t>(md.Vertices.size()), md.Vertices, &diag),
                    "Imported MorphData::Validate failed: " + diag);
        ok &= Check(std::abs(md.MorphData->Targets[0].DefaultWeight - 0.25f) < 1e-4f,
                    "Target 0 DefaultWeight must be 0.25");
        const int32_t smileIdx = md.MorphData->FindTargetIndex("Smile");
        ok &= Check(smileIdx == 0, "Target 0 name must resolve as 'Smile'");

        const uint32_t aux2 = md.Vertices[2].MorphVertexIndexOrAux;
        const uint32_t spanStart = UnpackMorphVertexSpanStart(aux2);
        const uint32_t spanCount = UnpackMorphVertexSpanCount(aux2);
        ok &= Check(spanCount == 1u && spanStart < md.MorphData->CSRDeltas.size(),
                    "Vertex 2 must reference 1 CSR delta entry");
        if (spanCount >= 1u) {
            const auto& d = md.MorphData->CSRDeltas[spanStart];
            ok &= Check(glm::length(d.DeltaPos - glm::vec3(0.6f, 0.0f, 0.0f)) < 1e-4f,
                        "Vertex 2 CSR DeltaPos mismatch");
            ok &= Check(glm::length(d.DecodeDeltaNormal() - glm::vec3(0.0f, 0.25f, -0.05f)) < 1e-3f,
                        "Vertex 2 CSR snorm16x2 DeltaNormal round-trip mismatch");
            ok &= Check(glm::length(d.DecodeDeltaTangent() - glm::vec3(0.0f, 0.20f, 0.0f)) < 1e-3f,
                        "Vertex 2 CSR snorm16x2 DeltaTangent round-trip mismatch");
        }

        ok &= Check(!clips.empty(), "glTF weights animation must produce a clip");
        if (!clips.empty()) {
            const AnimationFloatCurve* curve = clips[0]->FindCurve(md.MorphData->Targets[0].Name);
            ok &= Check(curve != nullptr && std::abs(curve->Evaluate(0.5f) - 0.4f) < 1e-3f,
                        "Imported glTF weights curve must evaluate to ~0.4 at t=0.5");
        }

        // LOD0 retention + SKLG MRPH codec round-trip
        SkeletalMeshLODProfile prof{};
        prof.DeformationSupport = md.DeformationSupport;
        const auto lodRes = SkeletalMeshLODBuilder::Build(md, prof);
        ok &= Check(lodRes.Success && lodRes.Chain.Levels.size() == 1u &&
                    lodRes.Chain.DeformationSupport == SkeletalDeformationSupport::MorphTargets,
                    "SkeletalMeshLODBuilder must retain LOD0 for morph meshes");
        ok &= Check(!lodRes.Diagnostics.empty() &&
                    lodRes.Diagnostics[0].rfind("SKELETAL_LOD_MORPH_TARGETS_RETAINED_LOD0:", 0) == 0,
                    "Expected SKELETAL_LOD_MORPH_TARGETS_RETAINED_LOD0 diagnostic");

        std::vector<uint8_t> sklgBytes;
        ok &= Check(AnimationAssetCodec::EncodeGeometryWithLODs(
                        md, "M38Sig", SHA256Digest{}, prof, true, sklgBytes, &diag),
                    "EncodeGeometryWithLODs with MRPH failed: " + diag);
        SkeletalMeshData decoded;
        decoded.SkeletonRef = skel;
        std::string outSig;
        ok &= Check(AnimationAssetCodec::DecodeGeometry(sklgBytes, decoded, &outSig, &diag, "M38Sig"),
                    "DecodeGeometry with MRPH failed: " + diag);
        ok &= Check(decoded.MorphData != nullptr &&
                    decoded.DeformationSupport == SkeletalDeformationSupport::MorphTargets &&
                    decoded.MorphData->Targets == md.MorphData->Targets &&
                    decoded.MorphData->CSRDeltas == md.MorphData->CSRDeltas,
                    "Decoded MRPH data must match encoded CSR data bit-for-bit");
        ok &= Check(decoded.Validate(&diag), "Decoded morph SkeletalMeshData::Validate failed: " + diag);

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << "CPU: glTF import, CSR MRPH round-trip, LOD0 retention\n";
        return ok;
    }

    bool TestCodecCurvesPruneAndBounds() {
        bool ok = true;

        // 1. SceneSerializer round-trip of SkeletalMeshComponent morph overrides + space in name
        {
            Scene srcScene;
            Entity e = srcScene.CreateEntity("MorphActor");
            auto& smcCodec = e.AddComponent<SkeletalMeshComponent>();
            smcCodec.EnableCurveDrivenMorphs = false;
            smcCodec.SetMorphWeight("Brow Raise L", 0.625f);
            smcCodec.SetMorphWeight("JawOpen", 0.9f);

            const std::string yaml = SceneSerializer(&srcScene).SerializeToString();
            Scene dstScene;
            ok &= Check(SceneSerializer(&dstScene).DeserializeFromString(yaml),
                        "SceneSerializer DeserializeFromString failed");
            auto view = dstScene.GetRegistry().view<TagComponent, SkeletalMeshComponent>();
            bool foundDst = false;
            for (auto ent : view) {
                if (view.get<TagComponent>(ent).Tag == "MorphActor") {
                    foundDst = true;
                    const auto& dstSmc = view.get<SkeletalMeshComponent>(ent);
                    ok &= Check(!dstSmc.EnableCurveDrivenMorphs,
                                "EnableCurveDrivenMorphs=false must round-trip");
                    ok &= Check(dstSmc.MorphWeightOverrides.count("Brow Raise L") == 1u &&
                                std::abs(dstSmc.MorphWeightOverrides.at("Brow Raise L") - 0.625f) < 1e-4f,
                                "MorphWeightOverrides with spaces must round-trip");
                }
            }
            ok &= Check(foundDst, "Deserialized MorphActor missing SkeletalMeshComponent");
        }

        // 2. 40 targets: curve precedence < component override + deterministic top-32 prune + conservative bounds
        auto rig = std::make_shared<Skeleton>("M38PruneRig");
        Bone root{}; root.Name = "Root"; root.ParentID = -1; root.InverseBindMatrix = glm::mat4(1.0f);
        rig->AddBone(root);
        rig->RebuildDerivedData();

        SkeletalMeshData md;
        md.Name = "M38PruneMesh";
        md.SkeletonRef = rig;
        for (int i = 0; i < 3; ++i) {
            SkeletalVertex v{};
            v.Position = { static_cast<float>(i) * 0.1f, (i == 1) ? 0.2f : 0.0f, 0.0f };
            v.SetNormal({ 0.0f, 0.0f, 1.0f });
            v.SetTangent({ 1.0f, 0.0f, 0.0f, 1.0f });
            v.SetJointIndices({ 0u, 0u, 0u, 0u });
            v.SetJointWeights({ 1.0f, 0.0f, 0.0f, 0.0f });
            md.Vertices.push_back(v);
        }
        md.Indices = { 0u, 1u, 2u };
        SkeletalSubmesh submesh{};
        submesh.MaterialSlot = 0u;
        submesh.FirstIndex = 0u;
        submesh.IndexCount = 3u;
        md.Submeshes.push_back(submesh);
        SkeletalMaterialSlot matSlot{};
        matSlot.Id = "Default";
        matSlot.Name = "Default";
        md.MaterialSlots.push_back(matSlot);

        std::vector<SkeletalMorphTargetInput> inputs(40u);
        for (uint32_t t = 0u; t < 40u; ++t) {
            inputs[t].Name = "T_" + std::to_string(t);
            inputs[t].DefaultWeight = (t == 1u) ? 0.12f : 0.0f;
            inputs[t].Deltas.push_back({ 0u, { 0.05f, 0.0f, 0.0f }, {}, {}, false, false });
        }
        md.MorphData = std::make_shared<SkeletalMorphTargetData>();
        ok &= Check(SkeletalMorphTargetData::BuildFromSparseInput(3u, inputs, md.Vertices, *md.MorphData),
                    "40-target BuildFromSparseInput failed");
        md.DeformationSupport = SkeletalDeformationSupport::MorphTargets;
        glm::vec3 sc(0.0f); float sr = 0.0f;
        SkeletalMeshLODBuilder::ComputeBounds(md.Vertices, md.BoundsMin, md.BoundsMax, sc, sr);
        std::string meshDiag;
        auto skelMesh = SkeletalMesh::Create(std::move(md), &meshDiag);
        ok &= Check(skelMesh != nullptr, "40-target SkeletalMesh::Create failed: " + meshDiag);
        if (!skelMesh) return false;

        auto clip = std::make_shared<AnimationClip>("MorphCurves", 1.0f, 30.0f);
        AnimationFloatCurve fc;
        fc.Name = "T_0";
        fc.Keys = { { 0.0f, 0.5f }, { 1.0f, 0.5f } };
        clip->SetCurves({ fc });

        AnimatorControllerDefinition def;
        def.Id = GenerateAnimationId();
        def.Name = "MorphCtrl";
        def.CompatibilitySignature = SkeletonDefinition::ComputeSignature(rig->GetBones());
        StateDefinition st;
        st.Id = GenerateAnimationId();
        st.Name = "Idle";
        st.NodeType = AnimationNodeType::Clip;
        st.MotionAssetRef = "clip://morph";
        st.Loop = true;
        def.EntryStateId = st.Id;
        def.States.push_back(st);
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{ { "clip://morph", clip } };
        auto prog = CompiledControllerProgram::Compile(def, rig, clips);
        ok &= Check(prog != nullptr, "Controller compile with float curve failed");

        auto sm = std::make_shared<AnimationStateMachine>("MorphSM");
        sm->SetResourceRig(rig);
        sm->SetSourceDefinition(def);
        sm->BindCompiledProgram(prog);
        auto animator = std::make_shared<Animator>(rig);
        animator->SetStateMachine(sm);
        animator->Update(0.1f);

        Scene scene;
        Entity actor = scene.CreateEntity("Actor");
        auto& smc = actor.AddComponent<SkeletalMeshComponent>();
        smc.Mesh = skelMesh;
        auto& ac = actor.AddComponent<AnimatorComponent>(animator);
        ac.CurrentLOD = 0;

        // First check curve alone sets T_0 = 0.5 and DefaultWeight sets T_1 = 0.12
        ResolvedSkeletalMorphFrame curveOnly{};
        ok &= Check(SceneAnimationSystem::ResolveSkeletalMorphWeights(*skelMesh, smc, &ac, nullptr, curveOnly),
                    "ResolveSkeletalMorphWeights curve-only failed");
        ok &= Check(curveOnly.ActiveWeights.size() == 2u &&
                    curveOnly.ActiveWeights[0].TargetIndex == 0u &&
                    std::abs(curveOnly.ActiveWeights[0].CurrWeight - 0.5f) < 1e-4f &&
                    curveOnly.ActiveWeights[1].TargetIndex == 1u &&
                    std::abs(curveOnly.ActiveWeights[1].CurrWeight - 0.12f) < 1e-4f,
                    "Curve must set T_0=0.5 and DefaultWeight must set T_1=0.12");

        // Now override T_0=0.95 (override > curve) and make all 40 targets active with ascending weights
        for (uint32_t t = 1u; t < 40u; ++t) {
            smc.SetMorphWeight("T_" + std::to_string(t), 0.10f + 0.01f * static_cast<float>(t));
        }
        smc.SetMorphWeight("T_0", 0.95f);

        ResolvedSkeletalMorphFrame pruned{};
        ok &= Check(SceneAnimationSystem::ResolveSkeletalMorphWeights(*skelMesh, smc, &ac, nullptr, pruned),
                    "ResolveSkeletalMorphWeights prune failed");
        ok &= Check(pruned.ActiveWeights.size() == kMaxActiveMorphTargetsPerDraw && pruned.PrunedTargetCount == 8u,
                    "Expected deterministic prune from 40 to 32 targets (PrunedTargetCount == 8)");
        ok &= Check(pruned.ActiveWeights[0].TargetIndex == 0u &&
                    std::abs(pruned.ActiveWeights[0].CurrWeight - 0.95f) < 1e-4f,
                    "Override T_0=0.95 must survive prune and beat curve");

        // Verify extraction expands world bounds conservatively
        const RenderWorld rw = ExtractRenderWorld(scene, {});
        ok &= Check(rw.Skins.size() == 1u, "ExtractRenderWorld must emit 1 RenderSkinInstance");
        if (rw.Skins.size() == 1u) {
            const auto& rs = rw.Skins[0];
            ok &= Check(rs.ActiveMorphWeights.size() == kMaxActiveMorphTargetsPerDraw,
                        "RenderSkinInstance must carry 32 active morph weights");
            ok &= Check(rs.MorphMaxAbsLocalDelta.x > 0.5f,
                        "RenderSkinInstance::MorphMaxAbsLocalDelta.x must reflect summed active deltas");
            ok &= Check(rs.WorldBoundsMin.x <= -rs.MorphMaxAbsLocalDelta.x + 1e-4f &&
                        rs.WorldBoundsMax.x >= 0.2f + rs.MorphMaxAbsLocalDelta.x - 1e-4f,
                        "WorldBounds must be conservatively expanded by MorphMaxAbsLocalDelta");
        }

        // MemoryDomain classification check
        const auto dom = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::MorphDeltaBuffers);
        ok &= Check(dom.Kind == MemoryDomainKind::LogicalBreakdown && dom.Name == "MorphDeltaBuffers",
                    "MemoryDomain::MorphDeltaBuffers must be LogicalBreakdown");

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << "CPU: Codec, curves vs overrides, top-32 prune, bounds, telemetry\n";
        return ok;
    }

    bool TestMorphGPUArenaAndCompute(RHI::RHIDevice& device, const MorphedRigBundle& rig, const char* tag) {
        bool ok = true;

        // A. RHIMorphDeltaArena growth + cache hit + telemetry return to baseline
        const uint64_t baseTelemetry = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::MorphDeltaBuffers).CurrentBytes;
        {
            RHI::RHIMorphDeltaArena arena;
            ok &= Check(arena.Init(16u, "M38TestArena"), std::string(tag) + ": arena.Init failed");
            std::vector<RHI::RHIMorphCSRDelta> smallDeltas(4u);
            RHI::RHIMorphDeltaAllocation a1{}, a1Cache{}, a2{};
            ok &= Check(arena.EnsureMeshUploaded(101ull, smallDeltas, a1) && a1.Valid && a1.BaseDeltaOffset == 1u,
                        std::string(tag) + ": small arena upload failed");
            ok &= Check(arena.EnsureMeshUploaded(101ull, smallDeltas, a1Cache) && a1Cache.BaseDeltaOffset == a1.BaseDeltaOffset,
                        std::string(tag) + ": arena cache hit failed");
            std::vector<RHI::RHIMorphCSRDelta> bigDeltas(32u);
            ok &= Check(arena.EnsureMeshUploaded(202ull, bigDeltas, a2) && a2.Valid &&
                        arena.GetStats().GrowthCount >= 1u,
                        std::string(tag) + ": arena growth failed");
            arena.Shutdown();
        }
        const uint64_t endTelemetry = MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::MorphDeltaBuffers).CurrentBytes;
        ok &= Check(endTelemetry == baseTelemetry, std::string(tag) + ": MorphDeltaBuffers telemetry leaked");

        // B. ComputeSkinningArena CSR space6 deformed VB + PrevPos readback
        RHI::RHISkinningPalettePool palettePool;
        RHI::RHIMorphDeltaArena morphArena;
        ComputeSkinningArena computeArena;
        ok &= Check(palettePool.Init() && palettePool.BeginFrame() &&
                    morphArena.Init(32u, "M38ComputeMorphArena") && computeArena.Init(device, 16u),
                    std::string(tag) + ": compute morph init failed");
        if (ok) {
            RHI::RHIMorphDeltaAllocation morphAlloc{};
            ok &= Check(morphArena.EnsureMeshUploaded(
                            rig.NativeView->GetMorphSourceId(), rig.NativeView->GetMorphDeltas(), morphAlloc) &&
                        morphAlloc.Valid,
                        std::string(tag) + ": EnsureMeshUploaded for compute failed");

            const std::array<RHI::RHIMorphActiveWeight, 2> activeW = {{
                { 0u, 1.0f, 0.25f, 0u },
                { 1u, 0.5f, 0.0f, 0u }
            }};
            RHI::RHISkinMorphParams mp{ morphAlloc.BaseDeltaOffset, activeW, true };

            const glm::mat4 idMat(1.0f);
            const std::vector<RenderPackedBoneMatrix3x4> idPal{ PackMat3x4(idMat), PackMat3x4(idMat) };
            const auto palAlloc = palettePool.AppendActorPalette(
                std::span<const glm::vec4>(&idPal[0].Row0, 6u),
                std::span<const glm::vec4>(&idPal[0].Row0, 6u),
                2u, false, nullptr, &mp);
            ok &= Check(palAlloc.Valid && palettePool.FlushToGPU(),
                        std::string(tag) + ": palettePool FlushToGPU failed");

            RenderWorld w{};
            RenderSkinInstance sk{};
            sk.EntityID = 50u;
            sk.StableUUID = 0x38A12ull;
            sk.Visible = true;
            sk.EnableNaniteDeformation = true;
            sk.NativeMesh = rig.NativeMesh;
            sk.NativeView = rig.NativeView;
            sk.ActiveBoneCount = 2u;
            sk.BoneMatrices = { idMat, idMat };
            sk.CurrPalette = idPal;
            sk.PrevPalette = idPal;
            sk.MorphMaxAbsLocalDelta = glm::vec3(0.60f, 0.15f, 0.0f);
            w.Skins.push_back(sk);

            RHI::RHICommandBuffer cmd;
            ComputeSkinningFrameSlice slice{};
            std::vector<RHI::RHISkinPaletteAllocation> allocs{ palAlloc };
            ok &= Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(),
                        std::string(tag) + ": compute cmd begin failed");
            ok &= Check(computeArena.PrepareFrame(
                            w, allocs, palettePool.GetActivePaletteSRV(),
                            palettePool.GetActiveDrawConstantsCBV(), 16u, slice,
                            nullptr, {}, {}, nullptr, nullptr,
                            morphArena.GetArenaSRV(), palettePool.GetActiveMorphWeightsSRV()) &&
                        slice.ActiveSkinCount == 1u,
                        std::string(tag) + ": ComputeSkinningArena::PrepareFrame CSR failed");
            ok &= Check(computeArena.RecordComputeDispatches(cmd),
                        std::string(tag) + ": compute dispatches failed");
            ok &= Check(cmd.End() && cmd.Submit(), std::string(tag) + ": compute submit failed");
            const auto tok = device.GetLastSubmittedToken();
            palettePool.EndFrame(tok);
            computeArena.MarkSlotSubmitted(tok);
            ok &= Check(device.WaitIdle(), std::string(tag) + ": WaitIdle failed");

            const auto& sa = slice.SkinAllocations[0];
            std::vector<uint8_t> vbBytes, prevBytes;
            ok &= Check(computeArena.ReadbackDeformedSliceForTest(
                            sa.VertexByteOffset, static_cast<uint64_t>(sa.VertexCount) * sizeof(RHI::RHIVertex3D), vbBytes) &&
                        computeArena.ReadbackDeformedSliceForTest(
                            sa.PrevPosByteOffset, static_cast<uint64_t>(sa.VertexCount) * sizeof(glm::vec4), prevBytes),
                        std::string(tag) + ": compute VB/PrevPos readback failed");

            const auto* defVerts = reinterpret_cast<const RHI::RHIVertex3D*>(vbBytes.data());
            const auto* prevPos = reinterpret_cast<const glm::vec4*>(prevBytes.data());
            const glm::vec3 expectedNormal = glm::normalize(glm::vec3(0.25f, 0.0f, 1.0f));
            for (uint32_t v = 0u; v < sa.VertexCount; ++v) {
                const glm::vec3 basePos = rig.MeshData.Vertices[v].Position;
                const glm::vec3 expCurr = basePos + glm::vec3(0.60f, 0.15f, 0.0f);
                const glm::vec3 expPrev = basePos + glm::vec3(0.15f, 0.0f, 0.0f);
                ok &= Check(glm::length(defVerts[v].Position - expCurr) < 1e-3f,
                            std::string(tag) + ": CSR Compute deformed position mismatch");
                ok &= Check(glm::length(defVerts[v].Normal - expectedNormal) < 1e-2f,
                            std::string(tag) + ": CSR Compute morphed normal mismatch");
                ok &= Check(glm::length(glm::vec3(prevPos[v]) - expPrev) < 1e-3f && prevPos[v].w > 0.5f,
                            std::string(tag) + ": CSR Compute PrevPos morph motion mismatch");
            }
        }
        computeArena.Shutdown();
        morphArena.Shutdown();
        palettePool.Shutdown();
        return ok;
    }

    bool TestMorphForwardAndObjectID(RHI::RHIDevice& device, const MorphedRigBundle& rig, const char* tag) {
        bool ok = true;
        constexpr uint32_t kW = 128u, kH = 128u;

        ScopedSceneRenderer ssr{ &device, {} };
        RHIObjectPicker picker;
        ok &= Check(ssr.Ren.Init(device, false) && picker.Init(device),
                    std::string(tag) + ": init RHISceneRenderer / RHIObjectPicker failed");
        if (!ok) return false;
        picker.Resize(kW, kH);

        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M38FwdCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        ok &= Check(col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M38FwdDep")),
                    std::string(tag) + ": forward RT init failed");
        auto vt = std::make_shared<RHI::RHIViewTargets>();
        RHI::RHIViewTargetDesc vtd{};
        vtd.Width = kW; vtd.Height = kH; vtd.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
        vtd.DepthFormat = RHI::RHITextureFormat::D32_FLOAT; vtd.HistoryCount = 2u; vtd.OwnPrimary = false;
        vtd.EnableVelocity = true;
        ok &= Check(vt->Configure(vtd, &col, &dep), std::string(tag) + ": ViewTargets configure failed");

        PerspectiveCamera cam;
        cam.SetPerspective(45.0f, 1.0f, 0.1f, 50.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 0.35f, 1.6f), glm::vec3(0.0f, 0.35f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 0.35f, 1.6f));

        SceneRenderSettings st = TestSupport::MakeMinimalRenderSettings();
        st.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        st.EnableShadows = true;
        st.EnableTAA = true; // activates Velocity.hlsl pass

        RenderMaterialData mat{};
        mat.AlbedoColor = { 0.9f, 0.25f, 0.2f, 1.0f };
        mat.Roughness = 0.6f;

        auto renderFrame = [&](float currW, float prevW, bool hasPrev, std::vector<uint32_t>& outRGBA, uint32_t& outLeftID, uint32_t& outRightID) {
            RenderWorld w{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.1f, 0.5f, 1.0f));
            sun.Intensity = 3.0f;
            sun.CastsShadows = true;
            w.DirectionalLight = sun;

            const glm::mat4 idMat(1.0f);
            RenderSkinInstance sk{};
            sk.EntityID = 777u;
            sk.StableUUID = 0x38F01ull;
            sk.Visible = true;
            sk.CastsShadows = true;
            sk.EnableNaniteDeformation = false;
            sk.RoutePolicy = SkinningRoutePolicy::VertexShader;
            sk.NativeMesh = rig.NativeMesh;
            sk.NativeView = rig.NativeView;
            sk.ActiveBoneCount = 2u;
            sk.BoneMatrices = { idMat, idMat };
            sk.CurrPalette = { PackMat3x4(idMat), PackMat3x4(idMat) };
            sk.PrevPalette = sk.CurrPalette;
            sk.SubmeshMaterials = { mat };
            if (std::abs(currW) > 1e-6f || std::abs(prevW) > 1e-6f) {
                sk.ActiveMorphWeights.push_back({ 0u, currW, prevW, 0u });
                sk.MorphMaxAbsLocalDelta = glm::vec3(std::max(std::abs(currW), std::abs(prevW)) * 0.60f, 0.0f, 0.0f);
                sk.HasPrevMorphWeights = hasPrev;
            }
            w.Skins.push_back(std::move(sk));

            ssr.Ren.RenderWorldView(w, cam, &col, &dep, st, nullptr, vt, true);
            if (!device.WaitIdle() || !ssr.Ren.WasLastRenderSuccessful()) return false;
            if (!ReadbackTexture(device, col, RHI::RHIResourceLayout::ShaderResource, outRGBA)) return false;

            picker.RenderPickingPass(w, cam, kW, kH);
            outLeftID = picker.ReadPixel(42u, 64u);
            outRightID = picker.ReadPixel(86u, 64u);
            return true;
        };

        std::vector<uint32_t> px0, px1;
        uint32_t left0 = 0u, right0 = 0u, left1 = 0u, right1 = 0u;
        ok &= Check(renderFrame(0.0f, 0.0f, false, px0, left0, right0),
                    std::string(tag) + ": Forward+ weight 0.0 render failed");
        ok &= Check(left0 == 777u && right0 == RHIObjectPicker::InvalidEntityID,
                    std::string(tag) + ": ObjectPicker unmorphed quad must hit left pixel only (L=" +
                    std::to_string(left0) + ", R=" + std::to_string(right0) + ")");

        ok &= Check(renderFrame(1.0f, 0.0f, true, px1, left1, right1),
                    std::string(tag) + ": Forward+ weight 1.0 render failed");
        ok &= Check(left1 == RHIObjectPicker::InvalidEntityID && right1 == 777u,
                    std::string(tag) + ": ObjectPicker morphed quad must shift hit to right pixel (L=" +
                    std::to_string(left1) + ", R=" + std::to_string(right1) + ")");

        uint64_t diffPixels = 0ull;
        for (size_t i = 0; i < px0.size() && i < px1.size(); ++i) {
            if (px0[i] != px1[i]) ++diffPixels;
        }
        ok &= Check(diffPixels > 100ull,
                    std::string(tag) + ": Forward+ rendered pixels must change visibly after morph (diff=" +
                    std::to_string(diffPixels) + ")");

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << tag << ": Forward+, Shadow, Velocity, ObjectID & Compute CSR morph parity\n";
        return ok;
    }

    bool RunGPUBackend(RHI::RHIType backend) {
        const char* tag = (backend == RHI::RHIType::Direct3D12) ? "Direct3D12" : "Vulkan";
#if defined(KITE_SOURCE_DIR)
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
#else
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory("Engine/Resources/Shaders");
#endif

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping GPU checks.\n";
            return true;
        }
        struct DevGuard {
            ~DevGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } devGuard;

        if (!RHI::RHIShaderCompiler::Get().IsInitialized() &&
            !Check(RHI::RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed")) {
            return false;
        }

        const uint64_t valBefore = RHI::GetRHIValidationErrorCount();
        bool ok = true;
        MorphedRigBundle rig{};
        ok &= Check(BuildClusteredMorphBundle(device, rig), std::string(tag) + ": BuildClusteredMorphBundle failed");
        if (ok) {
            ok &= TestMorphGPUArenaAndCompute(device, rig, tag);
            ok &= TestMorphForwardAndObjectID(device, rig, tag);
        }
        rig = {};
        const uint64_t valAfter = RHI::GetRHIValidationErrorCount();
        ok &= Check(valAfter == valBefore,
                    std::string(tag) + ": RHI validation errors detected (" + std::to_string(valAfter - valBefore) + ")");
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCPU = true;
    bool runGPU = true;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--cpu-only") {
            runCPU = true;
            runGPU = false;
        } else if (arg == "--gpu") {
            runCPU = false;
            runGPU = true;
        }
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    struct LocalJobGuard {
        bool Active = false;
        ~LocalJobGuard() {
            if (Active && JobSystem::IsInitialized()) {
                JobSystem::Shutdown();
            }
        }
    } jobGuard;
    if (!JobSystem::IsInitialized()) {
        JobSystem::Init(8u);
        jobGuard.Active = true;
    }

    bool ok = true;
    if (runCPU) {
        ok &= TestGltfImportAndSKLGCooking();
        ok &= TestCodecCurvesPruneAndBounds();
    }
    if (ok && runGPU) {
        ok &= RunGPUBackend(RHI::RHIType::Direct3D12);
        ok &= RunGPUBackend(RHI::RHIType::Vulkan);
    }

    subsystems.ShutdownAll();
    MemoryTelemetryRegistry::Get().Shutdown();

    std::cout << (ok ? "=== KiteM38MorphTargetsTests PASSED ===\n"
                     : "=== KiteM38MorphTargetsTests FAILED ===\n");
    return ok ? 0 : 1;
}
