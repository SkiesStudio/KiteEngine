#pragma once

#include <Kite/AnimationPose.hpp>
#include <Kite/AnimationPoseSIMD.hpp>
#include <Kite/Components.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/WindComponents.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace Kite::M30Bench {

    inline bool ReadbackTextureRGBA8(RHI::RHIDevice& device,
                                     const RHI::RHITexture& tex,
                                     RHI::RHIResourceLayout currentLayout,
                                     uint32_t width,
                                     uint32_t height,
                                     std::vector<uint8_t>& outBytes) {
        if (!tex.IsValid() || !device.WaitIdle()) {
            return false;
        }
        const auto& memAlign = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
        const uint32_t align = std::max<uint32_t>(256u, memAlign.uploadBufferTextureRow);
        const uint32_t rowBytes = width * 4u;
        const uint32_t rowPitch = (rowBytes + align - 1u) & ~(align - 1u);
        const uint32_t sliceAlign = std::max<uint32_t>(512u, memAlign.uploadBufferTextureSlice);
        const uint32_t slicePitch = (rowPitch * height + sliceAlign - 1u) & ~(sliceAlign - 1u);

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc bd{};
        bd.Size = slicePitch;
        bd.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        bd.DebugName = "M30BenchRB";
        if (!rb.Init(bd)) {
            return false;
        }

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Begin() || !cmd.KeepAlive(tex.AcquireLease()) || !cmd.KeepAlive(rb.AcquireLease())) {
            return false;
        }
        if (currentLayout != RHI::RHIResourceLayout::CopySource) {
            RHI::RHIBarrierGroup b;
            b.AddTexture(RHI::RHITextureBarrier{
                tex.GetNative(), currentLayout, RHI::RHIResourceLayout::CopySource,
                RHI::RHISubresourceRange{ 0u, 1u, 0u, 1u }
            });
            cmd.PipelineBarrier(b);
        }
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = slicePitch;
        nri::TextureRegionDesc region{};
        region.width = static_cast<uint16_t>(width);
        region.height = static_cast<uint16_t>(height);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
            return false;
        }

        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) {
            return false;
        }
        outBytes.clear();
        outBytes.reserve(static_cast<size_t>(rowBytes) * height);
        for (uint32_t y = 0; y < height; ++y) {
            const uint8_t* src = mapped + static_cast<size_t>(y) * rowPitch;
            outBytes.insert(outBytes.end(), src, src + rowBytes);
        }
        rb.Unmap();
        return true;
    }

    inline bool HasNonBlackPixels(const std::vector<uint8_t>& rgba8) {
        uint64_t lumSum = 0ull;
        for (size_t i = 0; i + 3u < rgba8.size(); i += 4u) {
            lumSum += static_cast<uint64_t>(rgba8[i]) + rgba8[i + 1u] + rgba8[i + 2u];
        }
        return lumSum > 0ull;
    }

    inline PerspectiveCamera EvaluateBenchmarkCameraSpline(double tNorm,
                                                           float aspectRatio,
                                                           float radius = 8.5f,
                                                           float baseHeight = 4.2f,
                                                           glm::vec3 lookTarget = { 0.0f, 0.5f, 0.0f }) {
        const float angle = static_cast<float>(tNorm * 6.28318530718);
        const glm::vec3 eye{
            std::sin(angle) * radius,
            baseHeight + 0.85f * std::sin(angle * 2.0f),
            std::cos(angle) * radius
        };
        PerspectiveCamera cam;
        cam.SetPerspective(60.0f, aspectRatio, 0.1f, 200.0f);
        cam.SetViewMatrix(glm::lookAt(eye, lookTarget, glm::vec3{ 0.0f, 1.0f, 0.0f }), eye);
        return cam;
    }

    inline std::shared_ptr<RHI::RHIMesh> BuildPlaneMesh(float halfExtent = 24.0f, const char* name = "M30_PlaneMesh") {
        auto mesh = std::make_shared<RHI::RHIMesh>();
        std::vector<RHI::RHIVertex3D> verts(4);
        verts[0].Position = { -halfExtent, 0.0f,  halfExtent };
        verts[1].Position = {  halfExtent, 0.0f,  halfExtent };
        verts[2].Position = {  halfExtent, 0.0f, -halfExtent };
        verts[3].Position = { -halfExtent, 0.0f, -halfExtent };
        verts[0].TexCoord = { 0.0f, 0.0f };
        verts[1].TexCoord = { 8.0f, 0.0f };
        verts[2].TexCoord = { 8.0f, 8.0f };
        verts[3].TexCoord = { 0.0f, 8.0f };
        for (auto& v : verts) {
            v.Normal = { 0.0f, 1.0f, 0.0f };
            v.Color = { 0.72f, 0.74f, 0.78f, 1.0f };
        }
        if (!mesh->Init(verts, { 0u, 1u, 2u, 0u, 2u, 3u }, name)) {
            return nullptr;
        }
        return mesh;
    }

    inline std::shared_ptr<RHI::RHIMesh> BuildBoxMesh(const char* name = "M30_BoxMesh") {
        auto mesh = std::make_shared<RHI::RHIMesh>();
        std::vector<RHI::RHIVertex3D> verts(8);
        const glm::vec3 pos[8] = {
            {-0.6f, -0.6f,  0.6f}, { 0.6f, -0.6f,  0.6f}, { 0.6f,  0.6f,  0.6f}, {-0.6f,  0.6f,  0.6f},
            {-0.6f, -0.6f, -0.6f}, { 0.6f, -0.6f, -0.6f}, { 0.6f,  0.6f, -0.6f}, {-0.6f,  0.6f, -0.6f}
        };
        for (size_t i = 0; i < 8; ++i) {
            verts[i].Position = pos[i];
            verts[i].Normal = glm::normalize(pos[i]);
            verts[i].TexCoord = { (i & 1u) ? 1.0f : 0.0f, (i & 2u) ? 1.0f : 0.0f };
            verts[i].Color = { 0.88f, 0.62f, 0.34f, 1.0f };
        }
        const std::vector<uint32_t> indices = {
            0,1,2, 0,2,3, 1,5,6, 1,6,2, 5,4,7, 5,7,6,
            4,0,3, 4,3,7, 3,2,6, 3,6,7, 4,5,1, 4,1,0
        };
        if (!mesh->Init(verts, indices, name)) {
            return nullptr;
        }
        return mesh;
    }

    struct CoreSceneHandles {
        std::vector<entt::entity> DynamicMeshEntities;
    };

    inline CoreSceneHandles BuildCanonicalCoreScene(Scene& scene,
                                                    uint32_t gridSide = 8u,
                                                    uint32_t pointLightCount = 32u) {
        CoreSceneHandles handles{};
        auto plane = BuildPlaneMesh(26.0f, "M30CorePlane");
        auto box = BuildBoxMesh("M30CoreBox");

        RHI::RHIMaterialDesc floorMd{};
        floorMd.Name = "M30CoreFloorMat";
        floorMd.ShadingModel = RHI::RHIShadingModel::WorldXZCaro;
        floorMd.BaseColor = { 0.42f, 0.44f, 0.47f, 1.0f };
        floorMd.Roughness = 0.72f;
        floorMd.Metallic = 0.08f;
        auto floorMat = std::make_shared<RHI::RHIMaterial>(floorMd);

        RHI::RHIMaterialDesc boxMd{};
        boxMd.Name = "M30CoreBoxMat";
        boxMd.ShadingModel = RHI::RHIShadingModel::SolidColor;
        boxMd.BaseColor = { 0.85f, 0.52f, 0.28f, 1.0f };
        boxMd.Roughness = 0.35f;
        boxMd.Metallic = 0.65f;
        auto boxMat = std::make_shared<RHI::RHIMaterial>(boxMd);

        {
            Entity eFloor = scene.CreateEntity("M30_Floor");
            auto& mc = scene.GetRegistry().emplace<MeshInstance3D>(static_cast<entt::entity>(eFloor));
            mc.RHIMeshAsset = plane;
            mc.RHIMaterialAsset = floorMat;
        }

        const float spacing = 2.0f;
        const float halfOffset = 0.5f * static_cast<float>(gridSide > 0u ? gridSide - 1u : 0u) * spacing;
        handles.DynamicMeshEntities.reserve(static_cast<size_t>(gridSide) * gridSide);
        for (uint32_t z = 0; z < gridSide; ++z) {
            for (uint32_t x = 0; x < gridSide; ++x) {
                Entity eBox = scene.CreateEntity("M30_Prop_" + std::to_string(z * gridSide + x));
                const entt::entity ent = static_cast<entt::entity>(eBox);
                auto& mc = scene.GetRegistry().emplace<MeshInstance3D>(ent);
                mc.RHIMeshAsset = box;
                mc.RHIMaterialAsset = boxMat;
                auto& tr = scene.GetRegistry().get<TransformComponent>(ent);
                tr.Translation = {
                    static_cast<float>(x) * spacing - halfOffset,
                    0.65f,
                    static_cast<float>(z) * spacing - halfOffset
                };
                scene.MarkTransformDirty(ent);
                handles.DynamicMeshEntities.push_back(ent);
            }
        }

        {
            Entity sun = scene.CreateEntity("M30_Sun");
            const entt::entity ent = static_cast<entt::entity>(sun);
            auto& dl = scene.GetRegistry().emplace<DirectionalLightComponent>(ent);
            dl.Color = { 1.0f, 0.96f, 0.90f };
            dl.Intensity = 3.0f;
            dl.CastShadows = true;
            scene.GetRegistry().get<TransformComponent>(ent).Rotation =
                glm::quat(glm::radians(glm::vec3{ -45.0f, 35.0f, 0.0f }));
            scene.MarkTransformDirty(ent);
        }

        for (uint32_t i = 0; i < pointLightCount; ++i) {
            Entity ePt = scene.CreateEntity("M30_PtLight_" + std::to_string(i));
            const entt::entity ent = static_cast<entt::entity>(ePt);
            auto& pt = scene.GetRegistry().emplace<PointLightComponent>(ent);
            const float a = static_cast<float>(i) * 6.2831853f / static_cast<float>(std::max(1u, pointLightCount));
            pt.Color = { 0.55f + 0.45f * std::sin(a), 0.55f + 0.45f * std::cos(a), 0.85f };
            pt.Intensity = 3.2f;
            pt.Radius = 7.5f;
            scene.GetRegistry().get<TransformComponent>(ent).Translation = {
                std::cos(a) * 6.5f,
                1.75f + 0.4f * std::sin(a * 3.0f),
                std::sin(a) * 6.5f
            };
            scene.MarkTransformDirty(ent);
        }

        {
            Entity eDecal = scene.CreateEntity("M30_Decal");
            const entt::entity ent = static_cast<entt::entity>(eDecal);
            auto& dc = scene.GetRegistry().emplace<DecalVolumeComponent>(ent);
            dc.Enabled = true;
            dc.BoxExtents = { 2.5f, 1.5f, 2.5f };
            dc.TintColor = { 0.20f, 0.65f, 0.95f, 1.0f };
            dc.Opacity = 0.75f;
            scene.GetRegistry().get<TransformComponent>(ent).Translation = { 0.0f, 0.25f, 0.0f };
            scene.MarkTransformDirty(ent);
        }

        {
            Entity eWind = scene.CreateEntity("M30_GlobalWind");
            auto& gw = scene.GetRegistry().emplace<GlobalWindComponent>(static_cast<entt::entity>(eWind));
            gw.Direction = { 0.85f, 0.0f, 0.52f };
            gw.BaseSpeed = 3.5f;
            gw.GustStrength = 2.0f;
            gw.Enabled = true;
        }

        scene.UpdateWorldTransforms();
        return handles;
    }

    inline bool LoadLiveSceneWithHeadlessFallback(Scene& scene,
                                                 const std::filesystem::path& relPath,
                                                 std::string& outError) {
        std::ifstream in(relPath, std::ios::binary);
        if (!in.is_open()) {
            outError = "Cannot open live scene: " + relPath.string();
            return false;
        }
        const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (data.empty()) {
            outError = "Live scene is empty: " + relPath.string();
            return false;
        }
        SceneSerializer ser(&scene);
        if (!ser.DeserializeFromString(data)) {
            outError = "SceneSerializer failed to deserialize: " + relPath.string();
            return false;
        }

        // In headless test runs where external asset packs are not mounted, ensure at least one visible fallback mesh + light
        bool hasRenderableMesh = false;
        auto meshView = scene.GetRegistry().view<MeshInstance3D>();
        for (auto ent : meshView) {
            if (meshView.get<MeshInstance3D>(ent).RHIMeshAsset != nullptr) {
                hasRenderableMesh = true;
                break;
            }
        }
        if (!hasRenderableMesh) {
            auto box = BuildBoxMesh("M30_LiveFallbackBox");
            RHI::RHIMaterialDesc md{};
            md.Name = "M30_LiveFallbackMat";
            md.ShadingModel = RHI::RHIShadingModel::SolidColor;
            md.BaseColor = { 0.45f, 0.75f, 0.85f, 1.0f };
            md.Roughness = 0.45f;
            auto mat = std::make_shared<RHI::RHIMaterial>(md);
            Entity e = scene.CreateEntity("M30_FallbackMesh");
            const entt::entity ent = static_cast<entt::entity>(e);
            auto& mc = scene.GetRegistry().emplace<MeshInstance3D>(ent);
            mc.RHIMeshAsset = box;
            mc.RHIMaterialAsset = mat;
            scene.GetRegistry().get<TransformComponent>(ent).Translation = { 0.0f, 0.5f, 0.0f };
            scene.MarkTransformDirty(ent);
        }
        if (scene.GetRegistry().view<DirectionalLightComponent>().empty()) {
            Entity sun = scene.CreateEntity("M30_FallbackSun");
            const entt::entity ent = static_cast<entt::entity>(sun);
            auto& dl = scene.GetRegistry().emplace<DirectionalLightComponent>(ent);
            dl.Intensity = 2.8f;
            scene.GetRegistry().get<TransformComponent>(ent).Rotation =
                glm::quat(glm::radians(glm::vec3{ -40.0f, 30.0f, 0.0f }));
            scene.MarkTransformDirty(ent);
        }
        scene.UpdateWorldTransforms();
        return true;
    }

    struct SIMDCrowdRig {
        Skeleton Rig;
        AnimationPoseSoA PoseA;
        AnimationPoseSoA PoseB;
        AnimationPoseSoA OutPose;
        std::vector<glm::mat4> GlobalMats;
        std::vector<PackedBoneMatrix3x4> PackedMats;
        std::vector<BoneTransform> UnpackedAoS;
        uint32_t ActorCount = 0u;

        void Init(uint32_t actorCount) {
            ActorCount = actorCount;
            Rig = Skeleton("M30_64BoneRig");
            for (int i = 0; i < 64; ++i) {
                Bone b;
                b.Name = "Bone_" + std::to_string(i);
                b.ParentID = (i == 0) ? -1 : (i - 1);
                b.BindTranslation = { 0.0f, i == 0 ? 1.0f : 0.06f, 0.0f };
                b.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                b.BindScale = { 1.0f, 1.0f, 1.0f };
                b.HasExplicitBindTRS = true;
                b.LocalTransform = glm::translate(glm::mat4(1.0f), b.BindTranslation);
                Rig.AddBone(b);
            }
            Rig.RebuildDerivedData();
            Rig.ComputeInverseBindMatrices();

            AnimationPose aosA, aosB;
            aosA.Transforms.resize(64u);
            aosB.Transforms.resize(64u);
            for (size_t i = 0; i < 64u; ++i) {
                aosA.Transforms[i] = BoneTransform({ 0.0f, 0.05f, 0.0f }, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), { 1.0f, 1.0f, 1.0f });
                aosB.Transforms[i] = BoneTransform({ 0.01f, 0.06f, 0.0f },
                    glm::normalize(glm::angleAxis(0.15f, glm::vec3{ 0.0f, 1.0f, 0.0f })),
                    { 1.0f, 1.0f, 1.0f });
            }
            PoseA.PackFromAoS(aosA.Transforms);
            PoseB.PackFromAoS(aosB.Transforms);
            OutPose.Resize(64u);
            GlobalMats.resize(64u);
            PackedMats.resize(64u);
            UnpackedAoS.resize(64u);
        }

        void StepAll(float weight) {
            for (uint32_t a = 0; a < ActorCount; ++a) {
                const float w = std::fmod(weight + static_cast<float>(a) * 0.013f, 1.0f);
                BlendPosesSoA(PoseA, PoseB, w, OutPose);
                OutPose.UnpackToAoS(UnpackedAoS);
                ComputeLinearFKAndSkinningPackedSIMD(
                    UnpackedAoS.data(),
                    Rig.GetFlatParentIndices().data(),
                    Rig.GetFlatInverseBindMatrices().data(),
                    64u, 64u,
                    Rig.GetFlatBindLocalMatrices().data(),
                    GlobalMats.data(),
                    PackedMats.data());
            }
        }
    };

    inline BenchmarkMetadata PopulateHostBenchmarkMetadata(const RHI::RHIDevice& device,
                                                           const char* backendLabel,
                                                           uint32_t width,
                                                           uint32_t height,
                                                           float renderScale,
                                                           const char* qualityPreset,
                                                           const std::string& driverVersion = {},
                                                           const std::string& commitHash = {}) {
        BenchmarkMetadata meta{};
        meta.GpuName = device.GetCapabilities().AdapterName;
        meta.VramBytes = device.GetCapabilities().DedicatedVideoMemory;
        meta.DriverVersion = driverVersion;
        meta.Backend = backendLabel ? backendLabel : "";
        meta.BuildConfig =
#if defined(NDEBUG)
            "Release";
#else
            "Debug";
#endif
        meta.Resolution = std::to_string(width) + "x" + std::to_string(height);
        meta.RenderScale = renderScale;
        meta.QualityPreset = qualityPreset ? qualityPreset : "High";
        meta.CommitHash = commitHash;

#if defined(_WIN32)
        auto readRegString = [](HKEY root, const char* subKey, const char* valueName) -> std::string {
            char buf[512]{};
            DWORD size = static_cast<DWORD>(sizeof(buf));
            if (RegGetValueA(root, subKey, valueName, RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS && size > 1u) {
                std::string s(buf);
                while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
                return s;
            }
            return {};
        };
        auto readRegDword = [](HKEY root, const char* subKey, const char* valueName, DWORD& outVal) -> bool {
            DWORD size = sizeof(DWORD);
            return RegGetValueA(root, subKey, valueName, RRF_RT_REG_DWORD, nullptr, &outVal, &size) == ERROR_SUCCESS;
        };

        meta.CpuName = readRegString(HKEY_LOCAL_MACHINE,
            "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString");
        const std::string prod = readRegString(HKEY_LOCAL_MACHINE,
            "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "ProductName");
        const std::string build = readRegString(HKEY_LOCAL_MACHINE,
            "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuildNumber");
        DWORD ubr = 0u;
        const bool hasUbr = readRegDword(HKEY_LOCAL_MACHINE,
            "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "UBR", ubr);
        if (!prod.empty() || !build.empty()) {
            meta.OsBuild = prod;
            if (!build.empty()) {
                if (!meta.OsBuild.empty()) meta.OsBuild += " (Build ";
                meta.OsBuild += build;
                if (hasUbr) meta.OsBuild += "." + std::to_string(ubr);
                if (!prod.empty()) meta.OsBuild += ")";
            }
        }
#endif
        return meta;
    }

} // namespace Kite::M30Bench
