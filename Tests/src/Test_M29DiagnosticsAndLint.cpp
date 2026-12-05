#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/ShaderPrewarmer.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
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
        std::filesystem::path Root;

        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteM29DiagLint_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root / "assets", ec);
        }

        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    KiteMeshSource MakeClosedOctahedronMesh(const std::string& name) {
        KiteMeshSource mesh;
        mesh.Name = name;
        mesh.Vertices = {
            {  1.0f,  0.0f,  0.0f },
            { -1.0f,  0.0f,  0.0f },
            {  0.0f,  1.0f,  0.0f },
            {  0.0f, -1.0f,  0.0f },
            {  0.0f,  0.0f,  1.0f },
            {  0.0f,  0.0f, -1.0f }
        };
        mesh.Normals = mesh.Vertices;
        mesh.UVs.assign(mesh.Vertices.size(), { 0.5f, 0.5f });
        mesh.Indices = {
            0, 2, 4,   4, 2, 1,   1, 2, 5,   5, 2, 0,
            4, 3, 0,   1, 3, 4,   5, 3, 1,   0, 3, 5
        };
        mesh.BoundingSize = { 2.0f, 2.0f, 2.0f };
        mesh.HalfExtent = { 1.0f, 1.0f, 1.0f };
        return mesh;
    }

    bool WriteProceduralSkeletalAssets(const std::filesystem::path& assetsDir,
                                       const std::string& baseName,
                                       uint32_t ringsY,
                                       uint32_t sectors,
                                       bool withSCLU,
                                       uint64_t seed) {
        SkeletonDefinition skelDef{};
        skelDef.Id = "skel_" + std::to_string(seed);
        skelDef.Name = baseName + "_Skel";
        Bone root{};
        root.ID = 0;
        root.Name = "Root";
        root.ParentID = -1;
        root.InverseBindMatrix = glm::mat4(1.0f);
        Bone upper{};
        upper.ID = 1;
        upper.Name = "Upper";
        upper.ParentID = 0;
        upper.InverseBindMatrix = glm::mat4(1.0f);
        skelDef.Bones = { root, upper };
        skelDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(skelDef.Bones);
        std::string err;
        if (!AnimationAssetCodec::SaveSkeleton((assetsDir / (baseName + "_skel.kiteasset")).string(), skelDef, &err)) {
            return false;
        }

        auto skel = std::make_shared<Skeleton>(skelDef.Name);
        skel->AddBone(root);
        skel->AddBone(upper);

        SkeletalMeshData meshData{};
        meshData.Name = baseName;
        meshData.SkeletonRef = skel;
        for (uint32_t iy = 0u; iy <= ringsY; ++iy) {
            const float ty = static_cast<float>(iy) / static_cast<float>(ringsY);
            const float y = ty * 2.0f;
            const float w1 = glm::clamp((ty - 0.35f) / 0.30f, 0.0f, 1.0f);
            const float w0 = 1.0f - w1;
            for (uint32_t is = 0u; is <= sectors; ++is) {
                const float ts = static_cast<float>(is) / static_cast<float>(sectors);
                const float ang = ts * 6.28318530718f;
                const float nx = std::cos(ang);
                const float nz = std::sin(ang);
                SkeletalVertex v{};
                v.Position = glm::vec3(nx * 0.25f, y, nz * 0.25f);
                v.Normal = glm::vec3(nx, 0.0f, nz);
                v.Tangent = glm::vec4(-nz, 0.0f, nx, 1.0f);
                v.TexCoord = glm::vec2(ts, ty);
                v.Color = glm::vec4(1.0f);
                v.JointIndices = glm::uvec4(0u, (w1 > 0.0f) ? 1u : 0u, 0u, 0u);
                v.JointWeights = glm::vec4(w0, w1, 0.0f, 0.0f);
                meshData.Vertices.push_back(v);
            }
        }
        const uint32_t stride = sectors + 1u;
        for (uint32_t iy = 0u; iy < ringsY; ++iy) {
            for (uint32_t is = 0u; is < sectors; ++is) {
                const uint32_t a = iy * stride + is;
                const uint32_t b = a + 1u;
                const uint32_t c = (iy + 1u) * stride + is;
                const uint32_t d = c + 1u;
                meshData.Indices.insert(meshData.Indices.end(), { a, c, b, b, c, d });
            }
        }
        SkeletalSubmesh sm{};
        sm.FirstIndex = 0u;
        sm.IndexCount = static_cast<uint32_t>(meshData.Indices.size());
        sm.MaterialSlot = 0u;
        meshData.Submeshes.push_back(sm);
        meshData.MaterialSlots.push_back({ "body", "Body", "" });
        meshData.BoundsMin = { -0.25f, 0.0f, -0.25f };
        meshData.BoundsMax = {  0.25f, 2.0f,  0.25f };

        const SHA256Digest key = SHA256Hasher::ComputeString(baseName);
        SkeletalMeshLODProfile lodProf{};
        if (!AnimationAssetCodec::BakeSkeletalMeshGeometryWithLODs(
                (assetsDir / (baseName + ".skelgeom")).string(),
                meshData,
                skelDef.CompatibilitySignature,
                key,
                lodProf,
                false,
                &err,
                nullptr,
                withSCLU,
                nullptr)) {
            return false;
        }

        SkeletalMeshDefinition meshDef{};
        meshDef.Id = "mesh_" + std::to_string(seed + 100ull);
        meshDef.Name = baseName;
        meshDef.SkeletonRef = baseName + "_skel.kiteasset";
        meshDef.GeometryRef = baseName + ".skelgeom";
        meshDef.MaterialSlots = meshData.MaterialSlots;
        return AnimationAssetCodec::SaveSkeletalMesh((assetsDir / (baseName + ".kiteasset")).string(), meshDef, &err);
    }

    bool TestCookerLintG005G006AndPassGroups() {
        bool ok = true;

        ok &= Check(ClassifyRenderPassGroup("VSMMarkPages") == "Shadow",
                    "VSMMarkPages pass must classify as Shadow");
        ok &= Check(ClassifyRenderPassGroup("VSMDirtyPyramid") == "Shadow",
                    "VSMDirtyPyramid pass must classify as Shadow");
        ok &= Check(ClassifyRenderPassGroup("VSMClusterCull") == "Shadow",
                    "VSMClusterCull pass must classify as Shadow");
        ok &= Check(ClassifyRenderPassGroup("VSMShadowRaster") == "Shadow",
                    "VSMShadowRaster pass must classify as Shadow");
        ok &= Check(ClassifyRenderPassGroup("ComputeSkinningArena") == "Geometry",
                    "ComputeSkinningArena pass must classify as Geometry");

        ScopedTempDir tmp("Smoke");
        const std::filesystem::path projPath = tmp.Root / "LintFixture.kiteproj";
        const std::filesystem::path scenePath = tmp.Root / "assets/Start.kitescene";
        ok &= Check(AssetSerializer::SaveToKiteText(tmp.Root / "assets/floor.kite", MakeClosedOctahedronMesh("Floor")),
                    "Save floor.kite");
        ok &= Check(WriteProceduralSkeletalAssets(tmp.Root / "assets", "rig_sclu", 16u, 12u, true, 81001ull),
                    "Bake rig_sclu");
        ok &= Check(WriteProceduralSkeletalAssets(tmp.Root / "assets", "rig_nosclu", 16u, 12u, false, 82001ull),
                    "Bake rig_nosclu");
        ok &= Check(WriteProceduralSkeletalAssets(tmp.Root / "assets", "rig_heavy", 80u, 80u, true, 83001ull),
                    "Bake rig_heavy");

        auto writeProject = [&](u32 vsmBudgetMB, u32 skelBudgetMB) {
            auto proj = std::make_shared<Project>();
            auto& cfg = proj->GetConfig();
            cfg.SchemaVersion = ProjectConfig::CurrentSchemaVersion;
            cfg.Name = "M29DiagLint";
            cfg.StartScene = "Start.kitescene";
            cfg.AssetDirectory = "assets";
            cfg.DefaultCookProfile = "Development";
            cfg.CookProfiles = ProjectConfig::MakeDefaultCookProfiles();
            for (auto& p : cfg.CookProfiles) {
                p.VSMPhysicalPoolBudgetMB = vsmBudgetMB;
                p.SkeletalDeformedArenaBudgetMB = skelBudgetMB;
            }
            ProjectSerializer ser(proj);
            return ser.Serialize(projPath);
        };

        auto writeScene = [&](const std::string& meshAsset, bool optIn, size_t count) {
            std::ostringstream oss;
            oss << "Scene: Smoke\nEntities:\n"
                << "  - Entity: 100\n    MeshInstance3D:\n      AssetPath: \"floor.kite\"\n";
            for (size_t i = 0; i < count; ++i) {
                oss << "  - Entity: " << (200ull + i) << "\n"
                    << "    SkeletalMeshComponent:\n"
                    << "      AssetPath: \"" << meshAsset << "\"\n"
                    << "      EnableNaniteDeformation: " << (optIn ? "true" : "false") << "\n";
            }
            std::string err;
            return FileSystem::WriteTextFileAtomically(scenePath, oss.str(), &err);
        };

        auto hasDiag = [](const AssetLintReport& r, CookGraphDiagnosticSeverity sev, const char* code) {
            for (const auto& d : r.Diagnostics) {
                if (d.Severity == sev && d.Code == code) return true;
            }
            return false;
        };

        ok &= Check(writeProject(64u, 32u) && writeScene("rig_sclu.kiteasset", true, 1u),
                    "Write clean M29 lint fixture");
        {
            const auto rep = AssetLinter::LintProject(projPath);
            ok &= Check(rep.Passed() && !hasDiag(rep, CookGraphDiagnosticSeverity::Error, "G005") &&
                        !hasDiag(rep, CookGraphDiagnosticSeverity::Warning, "G005") &&
                        !hasDiag(rep, CookGraphDiagnosticSeverity::Error, "G006") &&
                        !hasDiag(rep, CookGraphDiagnosticSeverity::Warning, "G006"),
                        "Clean M29 lint fixture must emit 0 G005/G006 diagnostics");
        }

        ok &= Check(writeProject(8u, 4u), "Write invalid M29 budgets");
        {
            const auto rep = AssetLinter::LintProject(projPath);
            ok &= Check(hasDiag(rep, CookGraphDiagnosticSeverity::Error, "G005") &&
                        hasDiag(rep, CookGraphDiagnosticSeverity::Error, "G006"),
                        "Out-of-range VSM/Skeletal budgets must emit G005 and G006 Errors");
        }

        ok &= Check(writeProject(32u, 32u) && writeScene("rig_nosclu.kiteasset", true, 1u),
                    "Write low VSM + missing SCLU fixture");
        {
            const auto rep = AssetLinter::LintProject(projPath);
            ok &= Check(hasDiag(rep, CookGraphDiagnosticSeverity::Warning, "G005") &&
                        hasDiag(rep, CookGraphDiagnosticSeverity::Warning, "G006"),
                        "32 MB VSM & missing SCLU must emit G005 & G006 Warnings");
        }

        ok &= Check(writeProject(64u, 8u) && writeScene("rig_heavy.kiteasset", true, 8u),
                    "Write over-budget skeletal crowd fixture");
        {
            const auto rep = AssetLinter::LintProject(projPath);
            ok &= Check(hasDiag(rep, CookGraphDiagnosticSeverity::Warning, "G006"),
                        "Over-budget 3-slot deformed arena crowd must emit Warning G006");
        }

        std::cout << "[INFO] Part 1 (CPU) AssetLinter G005/G006 & PassGroups: " << (ok ? "PASS" : "FAIL") << "\n";
        return ok;
    }

    bool TestShaderPrewarmerM29DualBackend() {
        bool ok = true;
        std::cout << "[INFO] Part 2 (CPU) Running ShaderPrewarmer for dx12,vulkan...\n" << std::flush;

        ShaderPrewarmRequest req{};
        req.ShaderDirectory = std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders";
        req.TargetBackends = "dx12,vulkan";
        req.IncludeEngineShaders = true;
        req.StrictEngineInventory = true;

        const ShaderPrewarmResult res = ShaderPrewarmer::Prewarm(req);
        ok &= Check(res.Success && res.ErrorMessage.empty(),
                    "ShaderPrewarmer M29 dual-backend prewarm failed: " + res.ErrorMessage);

        struct ExpectedCount {
            const char* Filename;
            size_t PerBackendCount;
        };
        const ExpectedCount expected[] = {
            { "VSMMarkPages.hlsl",         3u },
            { "VSMDirtyPyramid.hlsl",      2u },
            { "VSMClusterCull.hlsl",       5u },
            { "VSMClusterRasterSW.hlsl",   2u },
            { "VSMClusterRasterHW.hlsl",   8u },
            { "VisBufferSkeletalSkin.hlsl",4u },
            { "NaniteVisualize.hlsl",      2u }
        };

        std::map<std::pair<std::string, std::string>, size_t> counts;
        for (const auto& art : res.Artifacts) {
            ok &= Check(!art.Bytes.empty(), "Prewarm artifact has empty payload: " + art.Label);
            const size_t colon = art.Label.find(':');
            if (colon != std::string::npos) {
                const std::string fname = art.Label.substr(0, colon);
                ++counts[{ fname, art.BackendTag }];
            }
        }

        for (const auto& exp : expected) {
            for (const char* backend : { "dx12", "vulkan" }) {
                const size_t got = counts[{ exp.Filename, backend }];
                ok &= Check(got == exp.PerBackendCount,
                            std::string("ShaderPrewarmer ") + exp.Filename + " [" + backend + "] expected " +
                            std::to_string(exp.PerBackendCount) + " artifacts, got " + std::to_string(got));
            }
        }

        if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
            RHI::RHIShaderCompiler::Get().Shutdown();
        }
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory({});
        std::cout << "[INFO] Part 2 (CPU) ShaderPrewarmer M29 dual-backend (" << res.Artifacts.size()
                  << " artifacts): " << (ok ? "PASS" : "FAIL") << "\n" << std::flush;
        return ok;
    }

    struct ProceduralDeformedRig {
        SkeletalMeshData MeshData;
        SkeletalClusterData ClusterData;
        std::vector<uint8_t> PackedSCLUBlob;
        std::shared_ptr<RHI::RHISkinnedMesh> NativeMesh;
        std::shared_ptr<const RHI::RHISkinnedMeshView> NativeView;
    };

    RenderPackedBoneMatrix3x4 PackMat3x4(const glm::mat4& m) {
        RenderPackedBoneMatrix3x4 out{};
        out.Row0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
        out.Row1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
        out.Row2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
        return out;
    }

    bool BuildProceduralMultiBoneRig(uint32_t ringsY, uint32_t sectors, ProceduralDeformedRig& out) {
        out = {};
        auto skel = std::make_shared<Skeleton>("M29DiagRigSkel");
        Bone rootBone{};
        rootBone.Name = "Root";
        rootBone.ParentID = -1;
        rootBone.InverseBindMatrix = glm::mat4(1.0f);
        skel->AddBone(rootBone);
        Bone upperBone{};
        upperBone.Name = "UpperLimb";
        upperBone.ParentID = 0;
        upperBone.InverseBindMatrix = glm::mat4(1.0f);
        skel->AddBone(upperBone);
        out.MeshData.Name = "M29DiagRig";
        out.MeshData.SkeletonRef = skel;

        for (uint32_t iy = 0u; iy <= ringsY; ++iy) {
            const float ty = static_cast<float>(iy) / static_cast<float>(ringsY);
            const float y = ty * 2.0f;
            const float w1 = glm::clamp((ty - 0.35f) / 0.30f, 0.0f, 1.0f);
            const float w0 = 1.0f - w1;
            for (uint32_t is = 0u; is <= sectors; ++is) {
                const float ts = static_cast<float>(is) / static_cast<float>(sectors);
                const float ang = ts * 6.28318530718f;
                const float nx = std::cos(ang);
                const float nz = std::sin(ang);
                SkeletalVertex v{};
                v.Position = glm::vec3(nx * 0.28f, y, nz * 0.28f);
                v.Normal = glm::vec3(nx, 0.0f, nz);
                v.Tangent = glm::vec4(-nz, 0.0f, nx, 1.0f);
                v.TexCoord = glm::vec2(ts, ty);
                v.Color = glm::vec4(1.0f);
                v.JointIndices = glm::uvec4(0u, (w1 > 0.0f) ? 1u : 0u, 0u, 0u);
                v.JointWeights = glm::vec4(w0, w1, 0.0f, 0.0f);
                out.MeshData.Vertices.push_back(v);
            }
        }
        const uint32_t stride = sectors + 1u;
        for (uint32_t iy = 0u; iy < ringsY; ++iy) {
            for (uint32_t is = 0u; is < sectors; ++is) {
                const uint32_t a = iy * stride + is;
                const uint32_t b = a + 1u;
                const uint32_t c = (iy + 1u) * stride + is;
                const uint32_t d = c + 1u;
                out.MeshData.Indices.insert(out.MeshData.Indices.end(), { a, c, b, b, c, d });
            }
        }
        SkeletalSubmesh sm{};
        sm.FirstIndex = 0u;
        sm.IndexCount = static_cast<uint32_t>(out.MeshData.Indices.size());
        sm.MaterialSlot = 0u;
        out.MeshData.Submeshes.push_back(sm);
        out.MeshData.MaterialSlots.push_back({ "body", "Body", "" });
        out.MeshData.BoundsMin = { -0.28f, 0.0f, -0.28f };
        out.MeshData.BoundsMax = {  0.28f, 2.0f,  0.28f };

        const auto clusterRes = SkeletalClusterBuilder::Build(out.MeshData);
        if (!clusterRes.Success || clusterRes.Data.Clusters.size() < 4u) {
            return false;
        }
        out.ClusterData = clusterRes.Data;
        std::string err;
        if (!SkeletalClusterBuilder::PackGPUBlob(out.ClusterData, out.PackedSCLUBlob, &err)) {
            return false;
        }

        std::vector<RHI::RHISkinnedVertex3D> rhiVerts(out.MeshData.Vertices.size());
        for (size_t i = 0u; i < out.MeshData.Vertices.size(); ++i) {
            rhiVerts[i].Position = out.MeshData.Vertices[i].Position;
            rhiVerts[i].Normal = out.MeshData.Vertices[i].Normal;
            rhiVerts[i].Tangent = out.MeshData.Vertices[i].Tangent;
            rhiVerts[i].TexCoord = out.MeshData.Vertices[i].TexCoord;
            rhiVerts[i].Color = out.MeshData.Vertices[i].Color;
            rhiVerts[i].JointIndices = out.MeshData.Vertices[i].JointIndices;
            rhiVerts[i].JointWeights = out.MeshData.Vertices[i].JointWeights;
        }
        std::vector<RHI::RHISkinnedSubmesh> rhiSubs(1);
        rhiSubs[0].Name = "Body";
        rhiSubs[0].MaterialSlotIndex = 0u;
        rhiSubs[0].IndexOffset = 0u;
        rhiSubs[0].IndexCount = sm.IndexCount;
        rhiSubs[0].VertexOffset = 0u;
        rhiSubs[0].VertexCount = static_cast<uint32_t>(rhiVerts.size());
        rhiSubs[0].BoundingMin = out.MeshData.BoundsMin;
        rhiSubs[0].BoundingMax = out.MeshData.BoundsMax;

        out.NativeMesh = std::make_shared<RHI::RHISkinnedMesh>();
        if (!out.NativeMesh->Init(rhiVerts, out.MeshData.Indices, rhiSubs, "M29DiagRig") ||
            !out.NativeMesh->InitClusterMetadata(out.PackedSCLUBlob, static_cast<uint32_t>(out.ClusterData.Clusters.size()))) {
            return false;
        }
        out.NativeView = out.NativeMesh->CaptureView();
        return out.NativeView && out.NativeView->IsValid() && out.NativeView->HasClusterMetadata();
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
            default:                                    return RHIResourceLayout::ShaderResource;
        }
    }

    bool ReadbackRGBA8Texture(RHI::RHIDevice& device,
                              const RHI::RHITexture& tex,
                              std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid() || !device.WaitIdle()) {
            return false;
        }
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t align = std::max<uint32_t>(
            256u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rawRowBytes = w * static_cast<uint32_t>(sizeof(uint32_t));
        const uint32_t rowPitch = (rawRowBytes + align - 1u) & ~(align - 1u);
        const uint64_t byteSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = byteSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M29DiagReadback";
        if (!rb.Init(rbDesc)) {
            return false;
        }

        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease
            ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
            : std::nullopt;
        const auto curLayout = state.has_value()
            ? FromNRILayout(state->layout)
            : RHI::RHIResourceLayout::ShaderResource;

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) {
            return false;
        }
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (curLayout != RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.rowPitch = rowPitch;
        dl.slicePitch = static_cast<uint32_t>(byteSize);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        if (curLayout != RHI::RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, curLayout);
        }
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
            return false;
        }

        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) {
            return false;
        }
        outPixels.resize(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        mapped + static_cast<size_t>(y) * rowPitch,
                        rawRowBytes);
        }
        rb.Unmap();
        return true;
    }

    glm::vec4 UnpackRGBA8(uint32_t p) {
        return {
            static_cast<float>(p & 0xFFu) / 255.0f,
            static_cast<float>((p >> 8u) & 0xFFu) / 255.0f,
            static_cast<float>((p >> 16u) & 0xFFu) / 255.0f,
            static_cast<float>((p >> 24u) & 0xFFu) / 255.0f
        };
    }

    bool RunBackendDiagnosticsAndVisualizers(RHI::RHIType backend) {
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping M29 diagnostics GPU checks.\n";
            return true;
        }
        struct DeviceGuard {
            ~DeviceGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } dGuard;

        bool ok = true;
        const uint64_t valErrorsBefore = RHI::GetRHIValidationErrorCount();

        {
            RHISceneRenderer renderer;
            if (!renderer.Init(device, false)) {
                return Check(false, std::string(tag) + ": RHISceneRenderer::Init failed");
            }
            struct RendererGuard {
                RHI::RHIDevice* Dev;
                RHISceneRenderer* R;
                ~RendererGuard() {
                    if (Dev) Dev->WaitIdle();
                    if (R) R->Shutdown();
                }
            } rGuard{ &device, &renderer };

            constexpr uint32_t kW = 256u;
            constexpr uint32_t kH = 256u;
            RHI::RHITexture col, dep;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M29DiagCol");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            if (!col.Init(colDesc) ||
                !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M29DiagDep"))) {
                return Check(false, std::string(tag) + ": Render target init failed");
            }

            auto viewTargets = std::make_shared<RHI::RHIViewTargets>();
            RHI::RHIViewTargetDesc vtDesc{};
            vtDesc.Width = kW;
            vtDesc.Height = kH;
            vtDesc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            vtDesc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
            vtDesc.Samples = 1u;
            vtDesc.HistoryCount = 2u;
            vtDesc.OwnPrimary = false;
            vtDesc.EnableNormal = true;
            vtDesc.EnableVelocity = true;
            if (!viewTargets->Configure(vtDesc, &col, &dep)) {
                return Check(false, std::string(tag) + ": RHIViewTargets::Configure failed");
            }

            ProceduralDeformedRig rig{};
            ok &= Check(BuildProceduralMultiBoneRig(28u, 16u, rig),
                        std::string(tag) + ": BuildProceduralMultiBoneRig failed");

            auto cube = RHI::RHIMesh::CreateCube(1.0f);
            auto cubeView = cube ? cube->CaptureView() : nullptr;
            if (!cube || !cubeView) {
                return Check(false, std::string(tag) + ": Failed creating cube mesh");
            }

            RHI::RHIMaterialDesc md{};
            md.Name = "M29DiagMat";
            md.ShadingModel = RHI::RHIShadingModel::SolidColor;
            md.BaseColor = { 0.72f, 0.72f, 0.72f, 1.0f };
            md.Roughness = 0.50f;
            auto mat = std::make_shared<RHI::RHIMaterial>(md);

            RenderMaterialData matData{};
            matData.RHIMaterialAsset = mat;
            matData.AlbedoColor = md.BaseColor;
            matData.Roughness = 0.50f;

            const glm::mat4 pivotTo = glm::translate(glm::mat4(1.0f), { 0.0f, 1.0f, 0.0f });
            const glm::mat4 pivotFrom = glm::translate(glm::mat4(1.0f), { 0.0f, -1.0f, 0.0f });
            const glm::mat4 upperPose = pivotTo *
                glm::rotate(glm::mat4(1.0f), glm::radians(-55.0f), { 0.0f, 0.0f, 1.0f }) *
                pivotFrom;
            const glm::mat4 idBone(1.0f);

            RenderWorld world{};
            {
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(0.3f, 1.0f, -0.3f));
                sun.Color = { 1.0f, 1.0f, 1.0f };
                sun.Intensity = 2.5f;
                sun.AmbientIntensity = 0.15f;
                sun.CastsShadows = true;
                sun.MaxShadowDistance = 120.0f;
                world.DirectionalLight = sun;

                RenderMeshInstance floor{};
                floor.EntityID = 100u;
                floor.StableUUID = 0xE120001ull;
                floor.NativeMesh = cube;
                floor.NativeView = cubeView;
                floor.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -0.25f, -2.0f }),
                                                  { 16.0f, 0.5f, 16.0f });
                floor.PrevWorldTransform = floor.WorldTransform;
                floor.CastsShadows = false;
                floor.Material = matData;
                world.Meshes.push_back(std::move(floor));

                RenderMeshInstance pillar{};
                pillar.EntityID = 101u;
                pillar.StableUUID = 0xE120002ull;
                pillar.NativeMesh = cube;
                pillar.NativeView = cubeView;
                pillar.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 1.25f, 0.75f, -2.0f }),
                                                   { 0.6f, 1.5f, 0.6f });
                pillar.PrevWorldTransform = pillar.WorldTransform;
                pillar.CastsShadows = true;
                pillar.Material = matData;
                world.Meshes.push_back(std::move(pillar));

                RenderSkinInstance optInSkin{};
                optInSkin.EntityID = 201u;
                optInSkin.StableUUID = 0xE120003ull;
                optInSkin.Visible = true;
                optInSkin.CastsShadows = true;
                optInSkin.EnableNaniteDeformation = true;
                optInSkin.NativeMesh = rig.NativeMesh;
                optInSkin.NativeView = rig.NativeView;
                optInSkin.ActiveBoneCount = 2u;
                optInSkin.WorldTransform = glm::translate(glm::mat4(1.0f), { -0.45f, 0.0f, -1.6f });
                optInSkin.PrevWorldTransform = optInSkin.WorldTransform;
                optInSkin.HasMotionHistory = true;
                optInSkin.BoneMatrices = { idBone, upperPose };
                optInSkin.CurrPalette = { PackMat3x4(idBone), PackMat3x4(upperPose) };
                optInSkin.PrevPalette = { PackMat3x4(idBone), PackMat3x4(upperPose) };
                optInSkin.SubmeshMaterials = { matData };
                world.Skins.push_back(std::move(optInSkin));
            }

            PerspectiveCamera cam;
            cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);
            const glm::vec3 camEye{ 0.0f, 1.55f, 3.2f };
            const glm::vec3 camTarget{ 0.0f, 0.65f, -1.8f };
            cam.SetViewMatrix(glm::lookAt(camEye, camTarget, { 0.0f, 1.0f, 0.0f }), camEye);

            SceneRenderSettings settings{};
            settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityMeshShader;
            settings.EnableClusteredLighting = true;
            settings.EnableBindlessMaterials = true;
            settings.EnableShadows = true;
            settings.EnableVirtualShadowMaps = true;
            settings.VSMDirectionalClipmapCount = 4u;
            settings.VSMClipmap0WorldExtent = 16.0f;
            settings.VSMPhysicalPoolBudgetMB = 64u;
            settings.SkeletalDeformedArenaBudgetMB = 32u;
            settings.VSMFilter = VSMFilterMode::SoftPCF;
            settings.EnableSkybox = false;
            settings.EnableTAA = false;
            settings.EnableToneMapping = false;

            // Render 2 static frames with NaniteVisualize = None to populate VSM page cache & telemetry.
            settings.NaniteVisualize = NaniteVisualizeMode::None;
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, true);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": Frame 0 render failed");
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": Frame 1 render failed");

            const auto& diagF1 = renderer.GetDiagnostics().GetFrame();
            ok &= Check(diagF1.VSMTelemetry.Active &&
                        diagF1.VSMTelemetry.EffectiveShadowRoute == "VirtualShadowMaps" &&
                        diagF1.VSMTelemetry.ActiveDirectionalClipmaps >= 1u &&
                        diagF1.VSMTelemetry.PhysicalPagesAllocated > 0u &&
                        diagF1.VSMTelemetry.PhysicalPoolCapacityPages >= 1024u &&
                        diagF1.VSMTelemetry.PhysicalPoolBytes > 0ull &&
                        diagF1.VSMTelemetry.PhysicalPoolBudgetBytes == 64ull * 1024ull * 1024ull &&
                        diagF1.VSMTelemetry.CachedPagesReused > 0u &&
                        diagF1.VSMTelemetry.CacheHitRate > 0.0f,
                        std::string(tag) + ": RenderDiagnostics VSMTelemetry check failed");
            ok &= Check(diagF1.SkeletalNaniteTelemetry.Active &&
                        diagF1.SkeletalNaniteTelemetry.ActiveSkinCount == 1u &&
                        diagF1.SkeletalNaniteTelemetry.DeformedVertexCount > 0u &&
                        diagF1.SkeletalNaniteTelemetry.DeformedClusterCount > 0u &&
                        diagF1.SkeletalNaniteTelemetry.FallbackToSpace6Count == 0u &&
                        diagF1.SkeletalNaniteTelemetry.DeformedArenaUsedBytes > 0ull &&
                        diagF1.SkeletalNaniteTelemetry.DeformedArenaCapacityBytes > 0ull &&
                        diagF1.SkeletalNaniteTelemetry.DeformedArenaBudgetBytes == 32ull * 1024ull * 1024ull,
                        std::string(tag) + ": RenderDiagnostics SkeletalNaniteTelemetry check failed");
            ok &= Check(diagF1.NaniteTelemetry.Active &&
                        diagF1.NaniteTelemetry.VisualizeMode == NaniteVisualizeModeName(NaniteVisualizeMode::None),
                        std::string(tag) + ": RenderDiagnostics NaniteTelemetry baseline check failed");

            std::vector<uint32_t> pixelsNone, pixelsVsmPages, pixelsCacheHit, pixelsSkel;
            ok &= Check(ReadbackRGBA8Texture(device, col, pixelsNone),
                        std::string(tag) + ": Readback None failed");

            // Visualizer Mode 7: VirtualShadowPages
            settings.NaniteVisualize = NaniteVisualizeMode::VirtualShadowPages;
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": VirtualShadowPages render failed");
            ok &= Check(renderer.GetDiagnostics().GetFrame().NaniteTelemetry.VisualizeMode ==
                        NaniteVisualizeModeName(NaniteVisualizeMode::VirtualShadowPages),
                        std::string(tag) + ": VisualizeMode must report VSM Pages");
            ok &= Check(ReadbackRGBA8Texture(device, col, pixelsVsmPages),
                        std::string(tag) + ": Readback VirtualShadowPages failed");

            // Visualizer Mode 8: VirtualShadowCacheHit
            settings.NaniteVisualize = NaniteVisualizeMode::VirtualShadowCacheHit;
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": VirtualShadowCacheHit render failed");
            ok &= Check(renderer.GetDiagnostics().GetFrame().NaniteTelemetry.VisualizeMode ==
                        NaniteVisualizeModeName(NaniteVisualizeMode::VirtualShadowCacheHit),
                        std::string(tag) + ": VisualizeMode must report VSM Cache Hit");
            ok &= Check(ReadbackRGBA8Texture(device, col, pixelsCacheHit),
                        std::string(tag) + ": Readback VirtualShadowCacheHit failed");

            // Visualizer Mode 9: SkeletalNaniteClusters
            settings.NaniteVisualize = NaniteVisualizeMode::SkeletalNaniteClusters;
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": SkeletalNaniteClusters render failed");
            ok &= Check(renderer.GetDiagnostics().GetFrame().NaniteTelemetry.VisualizeMode ==
                        NaniteVisualizeModeName(NaniteVisualizeMode::SkeletalNaniteClusters),
                        std::string(tag) + ": VisualizeMode must report Skeletal Nanite Clusters");
            ok &= Check(ReadbackRGBA8Texture(device, col, pixelsSkel),
                        std::string(tag) + ": Readback SkeletalNaniteClusters failed");

            if (pixelsNone.size() == kW * kH && pixelsVsmPages.size() == kW * kH &&
                pixelsCacheHit.size() == kW * kH && pixelsSkel.size() == kW * kH) {
                uint32_t vsmChanged = 0u;
                std::set<uint32_t> distinctQuantizedVsmColors;
                uint32_t cacheHitGreenPx = 0u;
                uint32_t skelDimmedStaticPx = 0u;
                uint32_t skelBrightClusterPx = 0u;
                std::set<uint32_t> distinctSkelColors;

                for (size_t i = 0u; i < pixelsNone.size(); ++i) {
                    const glm::vec4 cNone = UnpackRGBA8(pixelsNone[i]);
                    const glm::vec4 cPages = UnpackRGBA8(pixelsVsmPages[i]);
                    const glm::vec4 cHit = UnpackRGBA8(pixelsCacheHit[i]);
                    const glm::vec4 cSkel = UnpackRGBA8(pixelsSkel[i]);

                    if (glm::length(glm::vec3(cNone) - glm::vec3(cPages)) > 0.08f) {
                        ++vsmChanged;
                    }
                    if (std::max({ cPages.r, cPages.g, cPages.b }) > 0.35f) {
                        const uint32_t qr = static_cast<uint32_t>(cPages.r * 15.0f);
                        const uint32_t qg = static_cast<uint32_t>(cPages.g * 15.0f);
                        const uint32_t qb = static_cast<uint32_t>(cPages.b * 15.0f);
                        distinctQuantizedVsmColors.insert((qr << 16u) | (qg << 8u) | qb);
                    }

                    if (cHit.g > cHit.r + 0.12f && cHit.g > cHit.b + 0.08f && cHit.g > 0.30f) {
                        ++cacheHitGreenPx;
                    }

                    const float maxS = std::max({ cSkel.r, cSkel.g, cSkel.b });
                    const float minS = std::min({ cSkel.r, cSkel.g, cSkel.b });
                    if (maxS <= 0.36f && (maxS - minS) <= 0.18f) {
                        ++skelDimmedStaticPx;
                    } else if (maxS > 0.40f && (maxS - minS) > 0.20f) {
                        ++skelBrightClusterPx;
                        const uint32_t qr = static_cast<uint32_t>(cSkel.r * 15.0f);
                        const uint32_t qg = static_cast<uint32_t>(cSkel.g * 15.0f);
                        const uint32_t qb = static_cast<uint32_t>(cSkel.b * 15.0f);
                        distinctSkelColors.insert((qr << 16u) | (qg << 8u) | qb);
                    }
                }

                std::cout << "[DIAG-M29-E1.2] " << tag
                          << " VSMChanged=" << vsmChanged
                          << " DistinctVSMColors=" << distinctQuantizedVsmColors.size()
                          << " CacheHitGreenPx=" << cacheHitGreenPx
                          << " SkelDimStatic=" << skelDimmedStaticPx
                          << " SkelBrightClusters=" << skelBrightClusterPx
                          << " DistinctSkelColors=" << distinctSkelColors.size() << "\n";

                ok &= Check(vsmChanged >= 16000u && distinctQuantizedVsmColors.size() >= 8u,
                            std::string(tag) + ": VirtualShadowPages must overlay multiple bright page colors across viewport");
                ok &= Check(cacheHitGreenPx >= 500u,
                            std::string(tag) + ": VirtualShadowCacheHit must show green cached static floor pages");
                ok &= Check(skelDimmedStaticPx >= 500u && skelBrightClusterPx >= 200u && distinctSkelColors.size() >= 4u,
                            std::string(tag) + ": SkeletalNaniteClusters must dim static geometry and highlight deformed skeletal clusters");
            }
        }

        const uint64_t valErrorsDelta = RHI::GetRHIValidationErrorCount() - valErrorsBefore;
        ok &= Check(!device.GetFirstError().has_value() && valErrorsDelta == 0ull,
                    std::string(tag) + ": Expected 0 RHI validation errors, delta=" + std::to_string(valErrorsDelta));
        std::cout << "[INFO] Part 3 (GPU " << tag << ") Diagnostics & Visualizers: " << (ok ? "PASS" : "FAIL") << "\n";
        return ok;
    }

} // namespace

int main() {
    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << dagErr << "\n";
        return 1;
    }

    bool ok = true;
    ok &= TestCookerLintG005G006AndPassGroups();
    ok &= TestShaderPrewarmerM29DualBackend();
    ok &= RunBackendDiagnosticsAndVisualizers(RHI::RHIType::Direct3D12);
    ok &= RunBackendDiagnosticsAndVisualizers(RHI::RHIType::Vulkan);

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM29DiagnosticsAndLintTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM29DiagnosticsAndLintTests PASSED\n";
    return 0;
}
