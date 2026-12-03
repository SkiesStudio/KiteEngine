#include "RenderTestCommon.hpp"

#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/AssetLinter.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/Components.hpp>
#include <Kite/CookManifest.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Log.hpp>
#include <Kite/Material.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/Package.hpp>
#include <Kite/Path.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/PrimitiveMesh.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectCooker.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VFXComponents.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

    using namespace Kite;

    struct TempDirCleanup {
        std::filesystem::path Path;
        bool KeepOnExit = true;
        ~TempDirCleanup() {
            if (!KeepOnExit && !Path.empty()) {
                std::error_code ec;
                std::filesystem::remove_all(Path, ec);
            }
        }
    };

    struct AssetStateGuard {
        std::filesystem::path PrevAssetDir = FileSystem::GetAssetDirectory();
        ~AssetStateGuard() {
            FileSystem::UnmountPackage();
            AssetManager::Shutdown();
            if (!PrevAssetDir.empty()) {
                FileSystem::SetAssetDirectory(PrevAssetDir);
            }
        }
    };

    struct JobGuard {
        explicit JobGuard(uint32_t threads = 2u) { JobSystem::Init(threads); }
        ~JobGuard() { JobSystem::Shutdown(); }
    };

    std::string ReadWholeText(const std::filesystem::path& p) {
        std::ifstream in(p, std::ios::binary);
        if (!in) return {};
        return { std::istreambuf_iterator<char>(in), {} };
    }

    std::string ToLowerCopy(std::string s) {
        for (char& c : s) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return s;
    }

    uint32_t TestCrc32(const uint8_t* data, size_t size) {
        uint32_t crc = 0xFFFFFFFFu;
        for (size_t i = 0; i < size; ++i) {
            crc ^= data[i];
            for (int b = 0; b < 8; ++b) {
                crc = (crc & 1u) ? ((crc >> 1u) ^ 0xEDB88320u) : (crc >> 1u);
            }
        }
        return crc ^ 0xFFFFFFFFu;
    }

    uint32_t TestAdler32(const uint8_t* data, size_t size) {
        uint32_t s1 = 1u, s2 = 0u;
        for (size_t i = 0; i < size; ++i) {
            s1 = (s1 + data[i]) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
        return (s2 << 16u) | s1;
    }

    void AppendBE32(std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
        out.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
        out.push_back(static_cast<uint8_t>(v & 0xFFu));
    }

    void AppendPngChunk(std::vector<uint8_t>& out, const char tag[4], const uint8_t* payload, size_t size) {
        AppendBE32(out, static_cast<uint32_t>(size));
        const size_t typeOffset = out.size();
        out.insert(out.end(), tag, tag + 4);
        if (size) out.insert(out.end(), payload, payload + size);
        const uint32_t crc = TestCrc32(out.data() + typeOffset, 4 + size);
        AppendBE32(out, crc);
    }

    bool WriteSolidPngRGBA8(const std::filesystem::path& path,
                            uint32_t width,
                            uint32_t height,
                            const std::array<uint8_t, 4>& rgba) {
        std::vector<uint8_t> pixels(size_t(width) * height * 4u);
        for (size_t i = 0; i < size_t(width) * height; ++i) {
            pixels[i * 4 + 0] = rgba[0];
            pixels[i * 4 + 1] = rgba[1];
            pixels[i * 4 + 2] = rgba[2];
            pixels[i * 4 + 3] = rgba[3];
        }
        const size_t stride = size_t(width) * 4u;
        const size_t rawSize = size_t(height) * (1u + stride);
        std::vector<uint8_t> raw(rawSize);
        for (uint32_t y = 0; y < height; ++y) {
            uint8_t* dst = raw.data() + size_t(y) * (1u + stride);
            dst[0] = 0;
            std::memcpy(dst + 1, pixels.data() + size_t(y) * stride, stride);
        }
        std::vector<uint8_t> zlib;
        zlib.push_back(0x78u);
        zlib.push_back(0x01u);
        zlib.push_back(0x01u);
        const uint16_t len16 = static_cast<uint16_t>(rawSize);
        const uint16_t nlen16 = static_cast<uint16_t>(~len16);
        zlib.push_back(static_cast<uint8_t>(len16 & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((len16 >> 8u) & 0xFFu));
        zlib.push_back(static_cast<uint8_t>(nlen16 & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((nlen16 >> 8u) & 0xFFu));
        zlib.insert(zlib.end(), raw.begin(), raw.end());
        AppendBE32(zlib, TestAdler32(raw.data(), raw.size()));

        std::vector<uint8_t> png{ 137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u };
        std::vector<uint8_t> ihdr;
        AppendBE32(ihdr, width);
        AppendBE32(ihdr, height);
        ihdr.push_back(8u);
        ihdr.push_back(6u);
        ihdr.push_back(0u);
        ihdr.push_back(0u);
        ihdr.push_back(0u);
        AppendPngChunk(png, "IHDR", ihdr.data(), ihdr.size());
        AppendPngChunk(png, "IDAT", zlib.data(), zlib.size());
        AppendPngChunk(png, "IEND", nullptr, 0);
        return FileSystem::WriteBinaryFileAtomically(path, png.data(), png.size());
    }

    bool WritePatternPngRGBA8(const std::filesystem::path& path,
                              uint32_t width,
                              uint32_t height,
                              const std::function<std::array<uint8_t, 4>(uint32_t x, uint32_t y)>& sampler) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        const size_t stride = size_t(width) * 4u;
        const size_t rawSize = size_t(height) * (1u + stride);
        std::vector<uint8_t> raw(rawSize, 0u);
        for (uint32_t y = 0; y < height; ++y) {
            uint8_t* dst = raw.data() + size_t(y) * (1u + stride);
            dst[0] = 0;
            for (uint32_t x = 0; x < width; ++x) {
                const auto px = sampler(x, y);
                const size_t off = 1u + size_t(x) * 4u;
                dst[off + 0] = px[0];
                dst[off + 1] = px[1];
                dst[off + 2] = px[2];
                dst[off + 3] = px[3];
            }
        }
        std::vector<uint8_t> zlib{ 0x78u, 0x01u, 0x01u };
        const uint16_t len16 = static_cast<uint16_t>(rawSize);
        const uint16_t nlen16 = static_cast<uint16_t>(~len16);
        zlib.push_back(static_cast<uint8_t>(len16 & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((len16 >> 8u) & 0xFFu));
        zlib.push_back(static_cast<uint8_t>(nlen16 & 0xFFu));
        zlib.push_back(static_cast<uint8_t>((nlen16 >> 8u) & 0xFFu));
        zlib.insert(zlib.end(), raw.begin(), raw.end());
        AppendBE32(zlib, TestAdler32(raw.data(), raw.size()));

        std::vector<uint8_t> png{ 137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u };
        std::vector<uint8_t> ihdr;
        AppendBE32(ihdr, width);
        AppendBE32(ihdr, height);
        ihdr.push_back(8u);
        ihdr.push_back(6u);
        ihdr.push_back(0u);
        ihdr.push_back(0u);
        ihdr.push_back(0u);
        AppendPngChunk(png, "IHDR", ihdr.data(), ihdr.size());
        AppendPngChunk(png, "IDAT", zlib.data(), zlib.size());
        AppendPngChunk(png, "IEND", nullptr, 0);
        return FileSystem::WriteBinaryFileAtomically(path, png.data(), png.size());
    }

    bool SaveSolidMaterial(const std::filesystem::path& path,
                           const std::string& name,
                           const glm::vec3& albedoRgb,
                           const glm::vec3& emissiveRgb,
                           const std::string& albedoTexRef = {},
                           SurfaceType surfaceType = SurfaceType::Opaque,
                           float alphaCutoff = 0.5f,
                           float roughness = 0.85f) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        Material mat(name);
        mat.SetSurfaceType(surfaceType);
        mat.SetAlphaCutoff(alphaCutoff);
        mat.SetCullMode(CullMode::None);
        mat.SetAlbedoColor(glm::vec4(albedoRgb, 1.0f));
        mat.SetEmissionColor(emissiveRgb);
        mat.SetEmissionIntensity(1.0f);
        mat.SetRoughness(roughness);
        mat.SetMetallic(0.0f);
        if (!albedoTexRef.empty()) {
            mat.SetAlbedoPath(albedoTexRef);
            mat.SetUseAlbedoMap(true);
        }
        return mat.Save(path);
    }

    bool WriteTexturedMaterialGraphAsset(const std::filesystem::path& path,
                                         const std::string& name,
                                         uint64_t identity,
                                         const std::string& textureRef,
                                         const std::string& surfaceType = "Opaque") {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        MaterialGraphDocument doc = MaterialGraph::Create(name);
        doc.Identity = identity;
        doc.SurfaceType = surfaceType;
        doc.CullMode = "None";
        doc.DepthWrite = true;

        MaterialGraphNode uvNode{};
        uvNode.ID = 2u;
        uvNode.Type = "InputUV";
        uvNode.Outputs.push_back({ "uv", MaterialValueType::Float2, {}, {} });
        doc.Nodes.push_back(std::move(uvNode));

        MaterialGraphNode texNode{};
        texNode.ID = 3u;
        texNode.Type = "SampleTexture2D";
        texNode.Properties.push_back({ "texturePath", textureRef, {} });
        texNode.Properties.push_back({ "colorSpace", std::string("sRGB"), {} });
        texNode.Properties.push_back({ "sampler", std::string("LinearClamp"), {} });
        texNode.Properties.push_back({ "fallback", std::string("White"), {} });
        MaterialGraphPin uvIn{};
        uvIn.Name = "uv";
        uvIn.Type = MaterialValueType::Float2;
        uvIn.Default = MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } };
        texNode.Inputs.push_back(std::move(uvIn));
        texNode.Outputs.push_back({ "rgba", MaterialValueType::Float4, {}, {} });
        texNode.Outputs.push_back({ "rgb", MaterialValueType::Float3, {}, {} });
        texNode.Outputs.push_back({ "a", MaterialValueType::Float, {}, {} });
        doc.Nodes.push_back(std::move(texNode));

        doc.Connections.push_back({ { 2u, "uv" }, { 3u, "uv" }, {} });
        doc.Connections.push_back({ { 3u, "rgb" }, { 1u, "BaseColor" }, {} });

        MaterialGraphDiagnostic diag;
        if (!MaterialGraph::Save(path, doc, &diag)) {
            std::cerr << "MaterialGraph::Save fail [" << diag.Code << "]: " << diag.Message << "\n";
            return false;
        }
        return true;
    }

    bool WriteTestSkinnedHeroAssets(const std::filesystem::path& assets,
                                    const std::string& bodyMatRef,
                                    const std::string& accentMatRef,
                                    const std::string& rigId) {
        SkeletonDefinition rigDef;
        rigDef.Id = rigId;
        rigDef.Name = "IntegratedRig";
        Bone b0; b0.ID = 0; b0.Name = "Root"; b0.ParentID = -1; b0.HasExplicitBindTRS = true; b0.LocalTransform = glm::mat4(1.0f);
        Bone b1; b1.ID = 1; b1.Name = "Sub0Bone"; b1.ParentID = 0; b1.HasExplicitBindTRS = true; b1.LocalTransform = glm::mat4(1.0f);
        Bone b2; b2.ID = 2; b2.Name = "Sub1Bone"; b2.ParentID = 0; b2.HasExplicitBindTRS = true; b2.LocalTransform = glm::mat4(1.0f);
        rigDef.Bones = { b0, b1, b2 };
        Skeleton runtimeRig("IntegratedRig");
        for (const auto& b : rigDef.Bones) runtimeRig.AddBone(b);
        RENDER_CHECK(runtimeRig.ComputeInverseBindMatrices(), "Computed inverse bind matrices");
        rigDef.Bones = runtimeRig.GetBones();
        rigDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(rigDef.Bones);
        RENDER_CHECK(AnimationAssetCodec::SaveSkeleton((assets / "anim/SharedRig.kiteasset").generic_string(), rigDef),
                     "Saved anim/SharedRig.kiteasset");

        SkeletalMeshData geo;
        geo.Name = "HeroCharacterGeo";
        geo.MaterialSlots = {
            { "slot_body", "Body", bodyMatRef },
            { "slot_accent", "Accent", accentMatRef }
        };
        auto appendQuad = [&](float minX, float maxX, uint32_t jointIdx, uint32_t slotIdx) {
            const uint32_t baseVert = static_cast<uint32_t>(geo.Vertices.size());
            const uint32_t firstIdx = static_cast<uint32_t>(geo.Indices.size());
            const glm::vec3 corners[4] = {
                { minX, -0.75f, 0.0f },
                { maxX, -0.75f, 0.0f },
                { maxX, +0.75f, 0.0f },
                { minX, +0.75f, 0.0f }
            };
            const glm::vec2 uvs[4] = { {0,0}, {1,0}, {1,1}, {0,1} };
            for (int c = 0; c < 4; ++c) {
                SkeletalVertex v;
                v.Position = corners[c];
                v.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                v.TexCoord = uvs[c];
                v.Color = glm::vec4(1.0f);
                v.AddBoneData(jointIdx, 1.0f);
                v.NormalizeWeights(0);
                geo.Vertices.push_back(v);
            }
            geo.Indices.insert(geo.Indices.end(), { baseVert, baseVert + 1, baseVert + 2, baseVert, baseVert + 2, baseVert + 3 });
            geo.Submeshes.push_back({ firstIdx, 6u, slotIdx });
        };
        appendQuad(-0.60f, -0.04f, 1u, 0u);
        appendQuad(+0.04f, +0.60f, 2u, 1u);
        geo.ComputeTangents();
        geo.ComputeJointInfluenceBounds();
        RENDER_CHECK(AnimationAssetCodec::BakeSkeletalMeshGeometry(
                         (assets / "anim/HeroCharacter.skelgeom").generic_string(),
                         geo, rigDef.CompatibilitySignature),
                     "Baked anim/HeroCharacter.skelgeom v3");

        SkeletalMeshDefinition meshDef;
        meshDef.Id = "m21-hero-mesh";
        meshDef.Name = "HeroCharacter";
        meshDef.SkeletonRef = "anim/SharedRig.kiteasset";
        meshDef.GeometryRef = "anim/HeroCharacter.skelgeom";
        meshDef.SourceImportPath = "raw/hero_source.fbx";
        meshDef.MaterialSlots = geo.MaterialSlots;
        RENDER_CHECK(AnimationAssetCodec::SaveSkeletalMesh((assets / "anim/HeroCharacter.kiteasset").generic_string(), meshDef),
                     "Saved anim/HeroCharacter.kiteasset");

        AnimationClipDefinition walkClip;
        walkClip.Id = "clip-hero-walk";
        walkClip.Name = "HeroWalk";
        walkClip.SkeletonRef = "anim/SharedRig.kiteasset";
        walkClip.CompatibilitySignature = rigDef.CompatibilitySignature;
        walkClip.Duration = 0.25f;
        walkClip.FrameRate = 60.0f;
        for (const char* boneName : { "Sub0Bone", "Sub1Bone" }) {
            AnimationChannel ch;
            ch.BoneName = boneName;
            ch.Positions = {
                { 0.00f, glm::vec3(0.0f, 0.00f, 0.0f) },
                { 0.25f, glm::vec3(0.0f, 0.85f, 0.0f) }
            };
            walkClip.Channels.push_back(std::move(ch));
        }
        RENDER_CHECK(AnimationAssetCodec::SaveAnimationClip((assets / "anim/HeroWalk.kiteasset").generic_string(), walkClip),
                     "Saved anim/HeroWalk.kiteasset");

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "ctrl-hero-integrated";
        ctrl.Name = "HeroController";
        ctrl.SkeletonRef = "anim/SharedRig.kiteasset";
        ctrl.CompatibilitySignature = rigDef.CompatibilitySignature;
        ctrl.EntryStateId = "s-walk";
        StateDefinition sWalk;
        sWalk.Id = "s-walk";
        sWalk.Name = "Walk";
        sWalk.NodeType = AnimationNodeType::Clip;
        sWalk.MotionAssetRef = "anim/HeroWalk.kiteasset";
        sWalk.Loop = true;
        ctrl.States = { sWalk };
        RENDER_CHECK(AnimationAssetCodec::SaveAnimatorController((assets / "anim/HeroController.kiteasset").generic_string(), ctrl),
                     "Saved anim/HeroController.kiteasset");

        const std::string rawStub = "; raw FBX stub excluded from Data.kitepak\n";
        RENDER_CHECK(FileSystem::WriteBinaryFileAtomically(assets / "raw/hero_source.fbx", rawStub.data(), rawStub.size()),
                     "Wrote excluded raw/hero_source.fbx");

        AnimationRetargetProfileDefinition retarget;
        retarget.Id = "prof-hero-retarget";
        retarget.Name = "HeroRetarget";
        retarget.SourceSkeletonRef = "anim/SharedRig.kiteasset";
        retarget.SourceRigSignature = rigDef.CompatibilitySignature;
        retarget.TargetSkeletonRef = "anim/SharedRig.kiteasset";
        retarget.TargetRigSignature = rigDef.CompatibilitySignature;
        retarget.SourceRootBoneName = "Root";
        retarget.TargetRootBoneName = "Root";
        retarget.JointMappings = {
            { "m0", "Root", "j-root", "Root", "j-root", RetargetChainRole::Root, true },
            { "m1", "Sub0Bone", "j-sub0", "Sub0Bone", "j-sub0", RetargetChainRole::Spine, true },
            { "m2", "Sub1Bone", "j-sub1", "Sub1Bone", "j-sub1", RetargetChainRole::Head, true }
        };
        std::string retargetErr;
        RENDER_CHECK(AnimationAssetCodec::SaveRetargetProfile(
                         (assets / "anim/HeroRetarget.kiteasset").generic_string(), retarget, &retargetErr),
                     ("Saved excluded anim/HeroRetarget.kiteasset: " + retargetErr).c_str());
        return true;
    }

    bool CopyDirectoryRecursiveClean(const std::filesystem::path& src, const std::filesystem::path& dst) {
        std::error_code ec;
        std::filesystem::remove_all(dst, ec);
        std::filesystem::create_directories(dst, ec);
        if (ec) return false;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(src)) {
            const auto rel = std::filesystem::relative(entry.path(), src);
            const auto norm = rel.generic_string();
            if (norm.rfind("Intermediate", 0) == 0 || norm.rfind("Export", 0) == 0) continue;
            const auto target = dst / rel;
            if (entry.is_directory()) {
                std::filesystem::create_directories(target, ec);
            } else if (entry.is_regular_file()) {
                std::filesystem::create_directories(target.parent_path(), ec);
                std::filesystem::copy_file(entry.path(), target, std::filesystem::copy_options::overwrite_existing, ec);
            }
            if (ec) return false;
        }
        return true;
    }

    bool AuthorIntegratedFixture(const std::filesystem::path& fixtureRootInput) {
        std::error_code ec;
        std::filesystem::remove_all(fixtureRootInput, ec);
        std::filesystem::create_directories(fixtureRootInput, ec);
        RENDER_CHECK(!ec, "Create fixture root");
        const std::filesystem::path fixtureRoot = std::filesystem::weakly_canonical(std::filesystem::absolute(fixtureRootInput, ec), ec);
        const auto assets = fixtureRoot / "assets";
        const auto projPath = fixtureRoot / "M21_IntegratedShowcase.kiteproj";
        const std::filesystem::path sourceRoot = KITE_TEST_SOURCE_DIR;

        for (const char* sub : { "scenes", "prefabs", "materials", "textures", "meshes", "anim", "vfx", "ui", "fonts", "raw" }) {
            std::filesystem::create_directories(assets / sub, ec);
            RENDER_CHECK(!ec, "Create fixture subdirectory");
        }

        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        // 1. ProjectConfig v2 with Development + Shipping profiles and deterministic RenderSettings
        {
            auto proj = Project::New(fixtureRoot);
            RENDER_CHECK(bool(proj), "Created Project instance");
            auto& cfg = proj->GetConfig();
            cfg.SchemaVersion = 2;
            cfg.Name = "M21_IntegratedShowcase";
            cfg.AssetDirectory = "assets";
            cfg.StartScene = "scenes/IntegratedShowcase.kitescene";
            cfg.RHIBackend = "Direct3D12";
            cfg.DefaultCookProfile = "Shipping";

            ProjectCookProfileConfig devProf;
            devProf.Name = "Development";
            devProf.MaxTextureResolution = 2048;
            devProf.TextureCompressionPolicy = "BCn";
            devProf.CompressionLevel = 3;
            devProf.RejectOversizedTextures = false;

            ProjectCookProfileConfig shipProf;
            shipProf.Name = "Shipping";
            shipProf.MaxTextureResolution = 1024;
            shipProf.TextureCompressionPolicy = "BCn";
            shipProf.CompressionLevel = 9;
            shipProf.RejectOversizedTextures = true;
            cfg.CookProfiles = { devProf, shipProf };

            cfg.HasAuthoredRenderSettings = true;
            cfg.RenderSettings.EnableShadows = false;
            cfg.RenderSettings.EnableSkybox = false;
            cfg.RenderSettings.EnableToneMapping = false;
            cfg.RenderSettings.EnableFXAA = false;
            cfg.RenderSettings.EnableTAA = false;
            cfg.RenderSettings.EnableGTAO = false;
            cfg.RenderSettings.EnableSSR = false;
            cfg.RenderSettings.EnableBloom = false;
            cfg.RenderSettings.EnableVolumetricFog = false;
            cfg.RenderSettings.EnableDDGI = false;
            cfg.RenderSettings.MSAASamples = 1;

            ProjectSerializer ser(proj);
            RENDER_CHECK(ser.Serialize(projPath), "Serialized M21_IntegratedShowcase.kiteproj v2");
        }

        // 2. Textures & HUD font
        RENDER_CHECK(WriteSolidPngRGBA8(assets / "textures/beacon_albedo.png", 16, 16, { 40, 235, 95, 255 }),
                     "Wrote shared runtime beacon_albedo.png");
        RENDER_CHECK(WriteSolidPngRGBA8(assets / "textures/editor_only_prefab_guide.png", 16, 16, { 255, 180, 0, 255 }),
                     "Wrote exclusive editor_only_prefab_guide.png");
        RENDER_CHECK(WriteSolidPngRGBA8(assets / "textures/editor_only_scene_guide.png", 16, 16, { 255, 120, 0, 255 }),
                     "Wrote exclusive editor_only_scene_guide.png");
        RENDER_CHECK(WriteSolidPngRGBA8(assets / "textures/vfx_editor_guide.png", 16, 16, { 200, 200, 40, 255 }),
                     "Wrote exclusive vfx_editor_guide.png");

        const auto m18Assets = sourceRoot / "Tests/Fixtures/M18/assets";
        std::filesystem::copy_file(m18Assets / "fonts/HudRoboto.ttf", assets / "fonts/HudRoboto.ttf",
                                   std::filesystem::copy_options::overwrite_existing, ec);
        RENDER_CHECK(!ec, "Copied HudRoboto.ttf from M18 fixture");
        std::filesystem::copy_file(m18Assets / "textures/HudBadge.png", assets / "textures/HudBadge.png",
                                   std::filesystem::copy_options::overwrite_existing, ec);
        RENDER_CHECK(!ec, "Copied HudBadge.png from M18 fixture");

        // 3. Static mesh (.kitemesh) for KTDC v3 BASE (.kitebin) M23 handoff
        {
            KiteMeshSource cube;
            cube.Name = "BeaconPillar";
            cube.PatternMode = 3;
            cube.ColorPrimary = glm::vec4(0.16f, 0.92f, 0.38f, 1.0f);
            cube.ColorSecondary = glm::vec4(0.10f, 0.65f, 0.28f, 1.0f);
            const auto h = 0.5f;
            const std::vector<std::array<glm::vec3, 4>> faces = {
                { glm::vec3{-h,-h, h}, glm::vec3{ h,-h, h}, glm::vec3{ h, h, h}, glm::vec3{-h, h, h} },
                { glm::vec3{ h,-h,-h}, glm::vec3{-h,-h,-h}, glm::vec3{-h, h,-h}, glm::vec3{ h, h,-h} },
                { glm::vec3{-h, h, h}, glm::vec3{ h, h, h}, glm::vec3{ h, h,-h}, glm::vec3{-h, h,-h} },
                { glm::vec3{-h,-h,-h}, glm::vec3{ h,-h,-h}, glm::vec3{ h,-h, h}, glm::vec3{-h,-h, h} },
                { glm::vec3{ h,-h, h}, glm::vec3{ h,-h,-h}, glm::vec3{ h, h,-h}, glm::vec3{ h, h, h} },
                { glm::vec3{-h,-h,-h}, glm::vec3{-h,-h, h}, glm::vec3{-h, h, h}, glm::vec3{-h, h,-h} }
            };
            const std::vector<glm::vec3> normals = {
                {0,0,1}, {0,0,-1}, {0,1,0}, {0,-1,0}, {1,0,0}, {-1,0,0}
            };
            const std::array<glm::vec2, 4> uvs = { glm::vec2{0,0}, glm::vec2{1,0}, glm::vec2{1,1}, glm::vec2{0,1} };
            for (size_t f = 0; f < faces.size(); ++f) {
                const uint32_t base = static_cast<uint32_t>(cube.Vertices.size());
                for (size_t c = 0; c < 4; ++c) {
                    cube.Vertices.push_back(faces[f][c]);
                    cube.Normals.push_back(normals[f]);
                    cube.UVs.push_back(uvs[c]);
                }
                cube.Indices.insert(cube.Indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
            }
            RENDER_CHECK(AssetSerializer::SaveToKiteText(assets / "meshes/beacon_pillar.kitemesh", cube),
                         "Saved meshes/beacon_pillar.kitemesh");
        }

        // 4. Materials
        RENDER_CHECK(SaveSolidMaterial(assets / "materials/M_Beacon.kiteasset", "M_Beacon",
                                       { 0.16f, 0.92f, 0.38f }, { 0.12f, 0.78f, 0.28f }, "textures/beacon_albedo.png") &&
                     SaveSolidMaterial(assets / "materials/M_EditorPrefabGuide.kiteasset", "M_EditorPrefabGuide",
                                       { 1.0f, 0.7f, 0.0f }, { 0.8f, 0.5f, 0.0f }, "textures/editor_only_prefab_guide.png") &&
                     SaveSolidMaterial(assets / "materials/M_EditorSceneGuide.kiteasset", "M_EditorSceneGuide",
                                       { 1.0f, 0.45f, 0.0f }, { 0.8f, 0.3f, 0.0f }, "textures/editor_only_scene_guide.png") &&
                     SaveSolidMaterial(assets / "materials/M_HeroBody.kiteasset", "M_HeroBody",
                                       { 1.0f, 0.90f, 0.10f }, { 1.0f, 0.88f, 0.08f }) &&
                     SaveSolidMaterial(assets / "materials/M_HeroAccent.kiteasset", "M_HeroAccent",
                                       { 1.0f, 0.15f, 0.85f }, { 0.95f, 0.12f, 0.82f }),
                     "Saved all M21 IntegratedShowcase materials");

        // 5. 3-level Nested Prefab Variants with EditorOnly subtree
        {
            const Kite::UUID baseUuid{ 210001001ULL };
            const Kite::UUID nestedUuid{ 210002001ULL };
            const Kite::UUID variantUuid{ 210003001ULL };

            PrefabDocument baseDoc;
            baseDoc.Name = "BaseProp";
            baseDoc.AssetUUID = baseUuid;
            baseDoc.SourcePath = assets / "prefabs/BaseProp.kiteasset";
            baseDoc.IsValid = true;
            baseDoc.RootNode.NodeUUID = Kite::UUID{ 210001100ULL };
            baseDoc.RootNode.Tag = "BasePropRoot";

            auto populateNodeCore = [](PrefabNode& node, const glm::vec3& pos, const glm::vec3& scale) {
                node.Transform.Translation = pos;
                node.Transform.Scale = scale;
                ComponentPropertyTree tagTree;
                tagTree.ComponentName = "TagComponent";
                tagTree.Properties["Tag"] = PropertyValue::FromString(node.Tag);
                node.SetComponentTree(std::move(tagTree));
                ComponentPropertyTree xfTree;
                xfTree.ComponentName = "TransformComponent";
                xfTree.Properties["Translation"] = PropertyValue::FromVec3(pos);
                xfTree.Properties["Rotation"] = PropertyValue::FromQuat(glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
                xfTree.Properties["Scale"] = PropertyValue::FromVec3(scale);
                node.SetComponentTree(std::move(xfTree));
            };

            PrefabNode beaconChild;
            beaconChild.NodeUUID = Kite::UUID{ 210001101ULL };
            beaconChild.ParentUUID = baseDoc.RootNode.NodeUUID;
            beaconChild.Tag = "BeaconMesh";
            populateNodeCore(beaconChild, glm::vec3(0.0f, 0.35f, 0.0f), glm::vec3(0.85f, 1.35f, 0.85f));
            ComponentPropertyTree meshTree;
            meshTree.ComponentName = "MeshInstance3D";
            meshTree.Properties["AssetPath"] = PropertyValue::FromString("meshes/beacon_pillar.kitemesh");
            meshTree.Properties["PatternMode"] = PropertyValue::FromInt(3);
            meshTree.Properties["Color1"] = PropertyValue::FromVec4(glm::vec4(0.18f, 0.92f, 0.40f, 1.0f));
            beaconChild.SetComponentTree(meshTree);
            ComponentPropertyTree matTree;
            matTree.ComponentName = "MaterialComponent";
            matTree.Properties["AssetPath"] = PropertyValue::FromString("materials/M_Beacon.kiteasset");
            beaconChild.SetComponentTree(matTree);

            PrefabNode editorGizmo;
            editorGizmo.NodeUUID = Kite::UUID{ 210001102ULL };
            editorGizmo.ParentUUID = baseDoc.RootNode.NodeUUID;
            editorGizmo.Tag = "PrefabEditorGizmo";
            populateNodeCore(editorGizmo, glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(1.0f));
            ComponentPropertyTree edState;
            edState.ComponentName = "EntityStateComponent";
            edState.Properties["EnabledSelf"] = PropertyValue::FromBool(true);
            edState.Properties["VisibleSelf"] = PropertyValue::FromBool(true);
            edState.Properties["HiddenInGame"] = PropertyValue::FromBool(false);
            edState.Properties["EditorOnly"] = PropertyValue::FromBool(true);
            editorGizmo.SetComponentTree(edState);
            ComponentPropertyTree edMesh;
            edMesh.ComponentName = "MeshInstance3D";
            edMesh.Properties["AssetPath"] = PropertyValue::FromString("builtin://cube");
            editorGizmo.SetComponentTree(edMesh);
            ComponentPropertyTree edMat;
            edMat.ComponentName = "MaterialComponent";
            edMat.Properties["AssetPath"] = PropertyValue::FromString("materials/M_EditorPrefabGuide.kiteasset");
            editorGizmo.SetComponentTree(edMat);

            baseDoc.RootNode.Children = { beaconChild, editorGizmo };
            RENDER_CHECK(PrefabSerializer::SavePrefabDocument(baseDoc.SourcePath, baseDoc),
                         "Saved prefabs/BaseProp.kiteasset");

            PrefabDocument nestedDoc;
            nestedDoc.Name = "NestedAnchor";
            nestedDoc.AssetUUID = nestedUuid;
            nestedDoc.SourcePath = assets / "prefabs/NestedAnchor.kiteasset";
            nestedDoc.IsValid = true;
            nestedDoc.RootNode.NodeUUID = Kite::UUID{ 210002100ULL };
            nestedDoc.RootNode.Tag = "NestedAnchorRoot";

            PrefabNode mountedBase;
            mountedBase.NodeUUID = Kite::UUID{ 210002101ULL };
            mountedBase.ParentUUID = nestedDoc.RootNode.NodeUUID;
            mountedBase.Tag = "MountedBase";
            mountedBase.NestedPrefabUUID = baseUuid;
            mountedBase.NestedPrefabRef = "prefabs/BaseProp.kiteasset";

            PrefabNode pedestal;
            pedestal.NodeUUID = Kite::UUID{ 210002102ULL };
            pedestal.ParentUUID = nestedDoc.RootNode.NodeUUID;
            pedestal.Tag = "Pedestal";
            populateNodeCore(pedestal, glm::vec3(0.0f, -0.55f, 0.0f), glm::vec3(0.90f, 0.35f, 0.90f));
            ComponentPropertyTree pedMesh;
            pedMesh.ComponentName = "MeshInstance3D";
            pedMesh.Properties["AssetPath"] = PropertyValue::FromString("builtin://cube");
            pedestal.SetComponentTree(pedMesh);
            ComponentPropertyTree pedMat;
            pedMat.ComponentName = "MaterialComponent";
            pedMat.Properties["AssetPath"] = PropertyValue::FromString("materials/M_Beacon.kiteasset");
            pedestal.SetComponentTree(pedMat);

            nestedDoc.RootNode.Children = { mountedBase, pedestal };
            RENDER_CHECK(PrefabSerializer::SavePrefabDocument(nestedDoc.SourcePath, nestedDoc),
                         "Saved prefabs/NestedAnchor.kiteasset");

            PrefabDocument variantDoc = PrefabComposer::CreateVariantDocument(nestedDoc.SourcePath, "VariantShowcase");
            variantDoc.AssetUUID = variantUuid;
            variantDoc.SourcePath = assets / "prefabs/VariantShowcase.kiteasset";
            variantDoc.BasePrefabRef = "prefabs/NestedAnchor.kiteasset";
            variantDoc.BasePrefabUUID = nestedUuid;
            variantDoc.PropertyOverrides.push_back({
                Kite::UUID{ 210002102ULL }, "TransformComponent", "Scale",
                PropertyValue::FromVec3(glm::vec3(1.30f, 0.45f, 1.30f)), false
            });
            RENDER_CHECK(PrefabSerializer::SavePrefabDocument(variantDoc.SourcePath, variantDoc),
                         "Saved prefabs/VariantShowcase.kiteasset");
        }

        // 6. M19 Skinned Character + AnimatorController + excluded raw FBX / RetargetProfile
        RENDER_CHECK(WriteTestSkinnedHeroAssets(assets, "materials/M_HeroBody.kiteasset", "materials/M_HeroAccent.kiteasset", "m21-integrated-rig"),
                     "Authored integrated skinned hero assets");

        // 7. M20 Multi-Emitter Deterministic CPU VFX + EditorOnly ref
        uint64_t vfxUuid = 0;
        {
            ParticleEffectDefinition effect;
            effect.SchemaVersion = 3;
            effect.Name = "MultiShowcaseVFX";
            effect.Seed = 1337u;
            effect.Looping = true;
            effect.Duration = 2.0f;
            effect.WarmStartSeconds = 0.25f;
            effect.EditorLayout.EditorOnlyRefs = { "textures/vfx_editor_guide.png" };

            auto makeEmitter = [](const std::string& id, const std::string& name,
                                  const glm::vec3& offset, const glm::vec4& color) {
                EmitterDefinition em;
                em.Id = id;
                em.Name = name;
                em.Enabled = true;
                em.RequestedRoute = VFXExecutionRoute::CPU;
                em.OutputKind = VFXOutputKind::Billboard;
                em.LocalTransform.Translation = offset;
                em.Config = ParticleEmitterConfig::CreateNeutral();
                em.Config.EmissionRate = 30.0f;
                em.Config.Lifetime = { 5.0f, 5.0f };
                em.Config.InitialSpeed = { 0.0f, 0.0f };
                em.Config.GravityModifier = 0.0f;
                em.Config.StartSize = { 1.4f, 1.4f };
                em.Config.EndSize = { 1.4f, 1.4f };
                em.Config.StartColor = color;
                em.Config.ColorOverLifetime = ColorGradient(color, color);
                em.Config.AlphaOverLifetime.SetConstant(1.0f);
                em.Config.BlendMode = ParticleBlendMode::AlphaBlend;
                em.Config.PlayOnAwake = true;
                em.Config.MaxParticles = 128;
                em.Config.Bursts.emplace_back(0.0f, 4u, 4u, 1u, 0.0f);
                return em;
            };

            effect.Emitters = {
                makeEmitter("em_red", "RedBurst", glm::vec3(-0.45f, 0.0f, 0.0f), glm::vec4(1.0f, 0.08f, 0.05f, 1.0f)),
                makeEmitter("em_cyan", "CyanStream", glm::vec3(+0.45f, 0.0f, 0.0f), glm::vec4(0.05f, 0.85f, 1.0f, 1.0f))
            };
            std::vector<VFXDiagnostic> diags;
            RENDER_CHECK(VFXAssetCodec::SaveToFile(PathToUtf8(assets / "vfx/MultiShowcaseVFX.kiteasset"), effect, &vfxUuid, &diags, true) &&
                         vfxUuid != 0,
                         "Saved vfx/MultiShowcaseVFX.kiteasset");
        }

        // 8. M18 Canvas HUD (.kiteasset)
        {
            const std::string hudText = R"(# KiteFileIdentity: 1 2101818181818181
Canvas {
    id: "integrated_hud_root"
    referenceResolution: [1280, 720]
    scaleMode: "ScaleWithScreenSize"
    matchWidthOrHeight: 0.5

    Panel {
        id: "top_hud_bar"
        anchorMin: [0.0, 0.0]
        anchorMax: [1.0, 0.0]
        pivot: [0.0, 0.0]
        anchoredPosition: [24, 16]
        sizeDelta: [-48, 68]
        backgroundColor: "#0D1524E6"
        borderColor: "#14D9C4CC"
        borderWidth: 2
        cornerRadius: 8
        padding: [12, 10, 12, 10]

        Row {
            id: "hud_row"
            anchorMin: [0.0, 0.0]
            anchorMax: [1.0, 1.0]
            pivot: [0.0, 0.0]
            anchoredPosition: [0, 0]
            sizeDelta: [0, 0]
            spacing: 14

            Image {
                id: "hud_badge"
                anchorMin: [0.0, 0.5]
                anchorMax: [0.0, 0.5]
                pivot: [0.0, 0.5]
                anchoredPosition: [0, 0]
                sizeDelta: [44, 44]
                texture: "textures/HudBadge.png"
                tintColor: "#FFFFFFFF"
            }

            Text {
                id: "status_title"
                text: "M21 INTEGRATED: {Hud.Status ?? STANDBY} [{Hud.ActionCount ?? 0}]"
                font: "fonts/HudRoboto.ttf"
                fontSize: 22
                color: "#EBF5FFFF"
                autoSize: true
            }
        }
    }

    Column {
        id: "action_col"
        anchorMin: [0.0, 1.0]
        anchorMax: [0.0, 1.0]
        pivot: [0.0, 1.0]
        anchoredPosition: [24, -20]
        sizeDelta: [240, 108]
        spacing: 10

        Button {
            id: "btn_action"
            anchorMin: [0.0, 0.0]
            anchorMax: [0.0, 0.0]
            pivot: [0.0, 0.0]
            anchoredPosition: [0, 0]
            sizeDelta: [220, 44]
            normalColor: "#0F766EE6"
            hoverColor: "#14B8A6FF"
            pressedColor: "#0D9488FF"
            borderColor: "#2DD4BFFF"
            borderWidth: 2
            cornerRadius: 6
            onClick: "RuntimeVerify.Primary"
            navDown: "btn_secondary"

            Text {
                id: "btn_action_lbl"
                anchoredPosition: [14, 10]
                text: "PRIMARY ACTION"
                font: "fonts/HudRoboto.ttf"
                fontSize: 18
                color: "#F8FAFCFF"
                autoSize: true
            }
        }

        Button {
            id: "btn_secondary"
            anchorMin: [0.0, 0.0]
            anchorMax: [0.0, 0.0]
            pivot: [0.0, 0.0]
            anchoredPosition: [0, 0]
            sizeDelta: [220, 44]
            normalColor: "#334155E6"
            hoverColor: "#475569FF"
            pressedColor: "#1E293BFF"
            borderColor: "#94A3B8CC"
            borderWidth: 1.5
            cornerRadius: 6
            onClick: "RuntimeVerify.Secondary"
            navUp: "btn_action"

            Text {
                id: "btn_secondary_lbl"
                anchoredPosition: [14, 10]
                text: "SECONDARY ACTION"
                font: "fonts/HudRoboto.ttf"
                fontSize: 18
                color: "#E2E8F0FF"
                autoSize: true
            }
        }
    }
}
)";
            RENDER_CHECK(FileSystem::WriteTextFileAtomically(assets / "ui/IntegratedHUD.kiteasset", hudText),
                         "Saved ui/IntegratedHUD.kiteasset");
        }

        AssetManager::Sync();

        // 9. Scene combining Nested Prefab Variant, M18 HUD, M19 Skinned Character, M20 Multi-VFX & EditorOnly subtree
        {
            Scene scene;
            Entity sky = scene.CreateEntityWithUUID(Kite::UUID{ 2100001001ULL }, "DisabledSky");
            sky.AddComponent<SkyboxComponent>().Enabled = false;

            Entity cam = scene.CreateEntityWithUUID(Kite::UUID{ 2100001002ULL }, "MainCamera");
            cam.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.2f, 7.5f);
            auto& cc = cam.AddComponent<CameraComponent>();
            cc.Primary = true;
            cc.FOV = 55.0f;
            cc.NearClip = 0.1f;
            cc.FarClip = 100.0f;

            Entity light = scene.CreateEntityWithUUID(Kite::UUID{ 2100001003ULL }, "KeyLight");
            auto& dl = light.AddComponent<DirectionalLightComponent>();
            dl.CastShadows = false;
            dl.Intensity = 1.5f;
            dl.AmbientIntensity = 0.35f;

            Entity variantRoot = PrefabComposer::InstantiatePrefab(
                assets / "prefabs/VariantShowcase.kiteasset",
                &scene,
                nullptr,
                glm::vec3(0.0f, -0.1f, 0.0f),
                nullptr,
                nullptr);
            RENDER_CHECK(bool(variantRoot), "Instantiated 3-level nested prefab variant in scene");
            RENDER_CHECK(variantRoot.GetComponent<PrefabInstanceComponent>().SourceAssetPath == "prefabs/VariantShowcase.kiteasset",
                         "PrefabInstanceComponent recorded canonical relative SourceAssetPath");

            // Exercise scene-level override + revert-to-base before saving final scene
            std::vector<Entity> members;
            PrefabComposer::CollectPrefabInstanceMembers(variantRoot, members);
            Entity pedestalEnt{};
            for (Entity m : members) {
                if (m.GetComponent<TagComponent>().Tag == "Pedestal") {
                    pedestalEnt = m;
                    break;
                }
            }
            RENDER_CHECK(bool(pedestalEnt), "Located nested Pedestal member entity");
            pedestalEnt.GetComponent<TransformComponent>().Rotation = glm::quat(0.9238795f, 0.0f, 0.3826834f, 0.0f);
            RENDER_CHECK(PrefabComposer::RevertProperty(pedestalEnt, "TransformComponent", "Rotation"),
                         "Reverted Pedestal rotation override back to Variant default");
            pedestalEnt.GetComponent<TransformComponent>().Translation.y = -0.75f;

            Entity hero = scene.CreateEntityWithUUID(Kite::UUID{ 2100001004ULL }, "HeroActor");
            hero.GetComponent<TransformComponent>().Translation = glm::vec3(-2.4f, 0.0f, 0.0f);
            auto& skel = hero.AddComponent<SkeletalMeshComponent>();
            skel.AssetPath = "anim/HeroCharacter.kiteasset";
            skel.SkeletonPath = "anim/SharedRig.kiteasset";
            auto& anim = hero.AddComponent<AnimatorComponent>();
            anim.ControllerPath = "anim/HeroController.kiteasset";
            anim.Playing = true;
            anim.PlaybackSpeed = 1.0f;

            Entity vfxEnt = scene.CreateEntityWithUUID(Kite::UUID{ 2100001005ULL }, "VFXShowcaseActor");
            vfxEnt.GetComponent<TransformComponent>().Translation = glm::vec3(+2.35f, 0.0f, 0.0f);
            auto& vfx = vfxEnt.AddComponent<VFXComponent>();
            vfx.BindingMode = VFXBindingMode::Reference;
            vfx.EffectAsset = Kite::UUID(vfxUuid);
            vfx.AssetPath = "vfx/MultiShowcaseVFX.kiteasset";
            vfx.AutoPlay = true;
            vfx.Visible = true;
            vfx.SeedOverride = 1337u;
            vfx.InlineDefinition = {};

            Entity hud = scene.CreateEntityWithUUID(Kite::UUID{ 2100001006ULL }, "IntegratedHUD");
            auto& ui = hud.AddComponent<UICanvasComponent>();
            ui.AssetHandle = Kite::UUID{ 2101818181818181ULL };
            ui.AssetPath = "ui/IntegratedHUD.kiteasset";
            ui.SortOrder = 0;
            ui.Visible = true;

            Entity sceneEdRoot = scene.CreateEntityWithUUID(Kite::UUID{ 2100001007ULL }, "SceneEditorOnlyRoot");
            sceneEdRoot.SetEditorOnly(true);
            sceneEdRoot.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 3.0f, 0.0f);
            sceneEdRoot.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
            sceneEdRoot.AddComponent<MaterialComponent>().AssetPath = "materials/M_EditorSceneGuide.kiteasset";

            Entity sceneEdChild = scene.CreateEntityWithUUID(Kite::UUID{ 2100001008ULL }, "SceneEditorOnlySharedChild");
            sceneEdChild.SetParent(sceneEdRoot, false);
            sceneEdChild.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
            sceneEdChild.AddComponent<MaterialComponent>().AssetPath = "materials/M_Beacon.kiteasset";

            RENDER_CHECK(SceneSerializer(&scene).Serialize(assets / "scenes/IntegratedShowcase.kitescene"),
                         "Serialized scenes/IntegratedShowcase.kitescene");
        }

        return true;
    }

    CookSettings MakeM24CookSettings(const std::filesystem::path& projPath,
                                     const std::filesystem::path& assetsDir,
                                     const std::filesystem::path& exportDir,
                                     const std::string& targetBackends,
                                     const std::filesystem::path& derivedCacheDir) {
        CookSettings cook;
        cook.ProjectPath = projPath;
        cook.AssetDirectory = assetsDir;
        cook.OutputDirectory = exportDir;
        cook.PackageName = "Data.kitepak";
        cook.Profile = CookProfile::Shipping;
        cook.TargetBackends = targetBackends;
        cook.BakeMeshesToBinary = true;
        cook.CookTextures = true;
        cook.StripRawCookedTextures = true;
        cook.IncludeShaders = true;
        cook.PrewarmShaders = true;
        cook.ShaderDirectory = KITE_SHADER_DIR;
        cook.ExecutableDirectory = KITE_RUNTIME_DIR;
        cook.CopyExecutables = true;
        cook.RequireScriptsDll = false;
        cook.RunAssetLintPreflight = true;
        cook.DerivedCacheDirectory = derivedCacheDir;
        return cook;
    }

    bool AuthorM24ProbeDecalFixture(const std::filesystem::path& fixtureRootInput,
                                    std::filesystem::path& outProjPath,
                                    std::filesystem::path& outAssetsDir) {
        std::error_code ec;
        std::filesystem::remove_all(fixtureRootInput, ec);
        std::filesystem::create_directories(fixtureRootInput, ec);
        RENDER_CHECK(!ec, "M24 packaged fixture root created");
        const std::filesystem::path fixtureRoot = std::filesystem::weakly_canonical(std::filesystem::absolute(fixtureRootInput, ec), ec);
        const std::filesystem::path assets = fixtureRoot / "assets";
        const std::filesystem::path projPath = fixtureRoot / "M24_ProbeDecalShowcase.kiteproj";
        outProjPath = projPath;
        outAssetsDir = assets;

        for (const char* sub : { "scenes", "prefabs", "materials", "textures" }) {
            std::filesystem::create_directories(assets / sub, ec);
            RENDER_CHECK(!ec, "Created M24 fixture subfolder");
        }

        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        {
            auto proj = Project::New(fixtureRoot);
            RENDER_CHECK(bool(proj), "Created M24 Project");
            auto& cfg = proj->GetConfig();
            cfg.SchemaVersion = 2;
            cfg.Name = "M24_ProbeDecalShowcase";
            cfg.AssetDirectory = "assets";
            cfg.StartScene = "scenes/M24ProbeDecalShowcase.kitescene";
            cfg.RHIBackend = "Direct3D12";
            cfg.DefaultCookProfile = "Shipping";

            ProjectCookProfileConfig devProf;
            devProf.Name = "Development";
            devProf.MaxTextureResolution = 2048;
            devProf.TextureCompressionPolicy = "BCn";
            devProf.CompressionLevel = 3;
            devProf.RejectOversizedTextures = false;

            ProjectCookProfileConfig shipProf;
            shipProf.Name = "Shipping";
            shipProf.MaxTextureResolution = 1024;
            shipProf.TextureCompressionPolicy = "BCn";
            shipProf.CompressionLevel = 9;
            shipProf.RejectOversizedTextures = true;
            cfg.CookProfiles = { devProf, shipProf };

            cfg.HasAuthoredRenderSettings = true;
            cfg.RenderSettings.EnableShadows = false;
            cfg.RenderSettings.EnableSkybox = false;
            cfg.RenderSettings.EnableToneMapping = false;
            cfg.RenderSettings.EnableFXAA = false;
            cfg.RenderSettings.EnableTAA = false;
            cfg.RenderSettings.EnableGTAO = false;
            cfg.RenderSettings.EnableSSR = false;
            cfg.RenderSettings.EnableBloom = false;
            cfg.RenderSettings.EnableVolumetricFog = false;
            cfg.RenderSettings.EnableDDGI = false;
            cfg.RenderSettings.MSAASamples = 1;

            ProjectSerializer ser(proj);
            RENDER_CHECK(ser.Serialize(projPath), "Serialized M24_ProbeDecalShowcase.kiteproj v2");
        }

        RENDER_CHECK(WriteSolidPngRGBA8(assets / "textures/m24_decal_runtime.png", 16, 16, { 220, 40, 210, 255 }),
                     "Wrote textures/m24_decal_runtime.png");
        RENDER_CHECK(WriteSolidPngRGBA8(assets / "textures/m24_decal_editor_only.png", 16, 16, { 255, 220, 40, 255 }),
                     "Wrote textures/m24_decal_editor_only.png");

        RENDER_CHECK(SaveSolidMaterial(assets / "materials/M_M24Wall.kiteasset", "M_M24Wall",
                                       { 0.85f, 0.85f, 0.90f }, { 0.0f, 0.0f, 0.0f }) &&
                     SaveSolidMaterial(assets / "materials/M_M24DecalRuntime.kiteasset", "M_M24DecalRuntime",
                                       { 0.92f, 0.16f, 0.85f }, { 0.25f, 0.05f, 0.20f }, "textures/m24_decal_runtime.png") &&
                     SaveSolidMaterial(assets / "materials/M_M24DecalEditorOnly.kiteasset", "M_M24DecalEditorOnly",
                                       { 1.0f, 0.85f, 0.1f }, { 0.4f, 0.3f, 0.0f }, "textures/m24_decal_editor_only.png"),
                     "Saved M24 probe/decal materials");

        const Kite::UUID basePrefabUuid{ 240001001ULL };
        const Kite::UUID variantPrefabUuid{ 240002001ULL };
        const Kite::UUID wallNodeUuid{ 240001101ULL };
        const Kite::UUID probeNodeUuid{ 240001102ULL };
        const Kite::UUID decalNodeUuid{ 240001103ULL };

        {
            auto initCore = [](PrefabNode& node, const glm::vec3& pos, const glm::vec3& scale) {
                node.Transform.Translation = pos;
                node.Transform.Scale = scale;
                ComponentPropertyTree tagTree;
                tagTree.ComponentName = "TagComponent";
                tagTree.Properties["Tag"] = PropertyValue::FromString(node.Tag);
                node.SetComponentTree(std::move(tagTree));
                ComponentPropertyTree xfTree;
                xfTree.ComponentName = "TransformComponent";
                xfTree.Properties["Translation"] = PropertyValue::FromVec3(pos);
                xfTree.Properties["Rotation"] = PropertyValue::FromQuat(glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
                xfTree.Properties["Scale"] = PropertyValue::FromVec3(scale);
                node.SetComponentTree(std::move(xfTree));
            };

            PrefabDocument baseDoc;
            baseDoc.Name = "M24ProbeWallBase";
            baseDoc.AssetUUID = basePrefabUuid;
            baseDoc.SourcePath = assets / "prefabs/M24ProbeWallBase.kiteasset";
            baseDoc.IsValid = true;
            baseDoc.RootNode.NodeUUID = Kite::UUID{ 240001100ULL };
            baseDoc.RootNode.Tag = "M24WallBaseRoot";
            initCore(baseDoc.RootNode, glm::vec3(0.0f), glm::vec3(1.0f));

            PrefabNode wallNode;
            wallNode.NodeUUID = wallNodeUuid;
            wallNode.ParentUUID = baseDoc.RootNode.NodeUUID;
            wallNode.Tag = "DecalWall";
            initCore(wallNode, glm::vec3(0.0f, 0.0f, -2.5f), glm::vec3(4.0f, 3.0f, 0.5f));
            ComponentPropertyTree meshTree;
            meshTree.ComponentName = "MeshInstance3D";
            meshTree.Properties["AssetPath"] = PropertyValue::FromString("builtin://cube");
            meshTree.Properties["ReceiveDecals"] = PropertyValue::FromBool(true);
            meshTree.Properties["DecalReceiverMask"] = PropertyValue::FromUInt64(0x05u);
            wallNode.SetComponentTree(meshTree);
            ComponentPropertyTree matTree;
            matTree.ComponentName = "MaterialComponent";
            matTree.Properties["AssetPath"] = PropertyValue::FromString("materials/M_M24Wall.kiteasset");
            wallNode.SetComponentTree(matTree);

            PrefabNode probeNode;
            probeNode.NodeUUID = probeNodeUuid;
            probeNode.ParentUUID = baseDoc.RootNode.NodeUUID;
            probeNode.Tag = "PrefabDynamicProbe";
            initCore(probeNode, glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(1.0f));
            ComponentPropertyTree probeTree;
            probeTree.ComponentName = "ReflectionProbeComponent";
            probeTree.Properties["Enabled"] = PropertyValue::FromBool(true);
            probeTree.Properties["Shape"] = PropertyValue::FromString("Box");
            probeTree.Properties["BoxExtents"] = PropertyValue::FromVec3(glm::vec3(10.0f));
            probeTree.Properties["DynamicCapture"] = PropertyValue::FromBool(true);
            probeTree.Properties["CaptureResolution"] = PropertyValue::FromUInt64(64u);
            probeTree.Properties["CaptureMode"] = PropertyValue::FromString("Automatic");
            probeTree.Properties["StorageMode"] = PropertyValue::FromString("Octahedral");
            probeTree.Properties["BlendDistance"] = PropertyValue::FromFloat(1.5f);
            probeNode.SetComponentTree(probeTree);

            PrefabNode decalNode;
            decalNode.NodeUUID = decalNodeUuid;
            decalNode.ParentUUID = baseDoc.RootNode.NodeUUID;
            decalNode.Tag = "PrefabWallDecal";
            initCore(decalNode, glm::vec3(0.0f, 0.0f, -2.1f), glm::vec3(1.0f));
            ComponentPropertyTree decalTree;
            decalTree.ComponentName = "DecalVolumeComponent";
            decalTree.Properties["Enabled"] = PropertyValue::FromBool(true);
            decalTree.Properties["MaterialPath"] = PropertyValue::FromString("materials/M_M24DecalRuntime.kiteasset");
            decalTree.Properties["BoxExtents"] = PropertyValue::FromVec3(glm::vec3(1.8f, 1.8f, 1.5f));
            decalTree.Properties["Priority"] = PropertyValue::FromInt(3);
            decalTree.Properties["SortOrder"] = PropertyValue::FromInt(2);
            decalTree.Properties["LayerMask"] = PropertyValue::FromUInt64(0x03u);
            decalTree.Properties["Opacity"] = PropertyValue::FromFloat(0.85f);
            decalTree.Properties["EditorOnly"] = PropertyValue::FromBool(false);
            decalNode.SetComponentTree(decalTree);

            baseDoc.RootNode.Children = { wallNode, probeNode, decalNode };
            RENDER_CHECK(PrefabSerializer::SavePrefabDocument(baseDoc.SourcePath, baseDoc),
                         "Saved prefabs/M24ProbeWallBase.kiteasset");

            PrefabDocument variantDoc = PrefabComposer::CreateVariantDocument(baseDoc.SourcePath, "M24ProbeWallVariant");
            variantDoc.AssetUUID = variantPrefabUuid;
            variantDoc.SourcePath = assets / "prefabs/M24ProbeWallVariant.kiteasset";
            variantDoc.BasePrefabRef = "prefabs/M24ProbeWallBase.kiteasset";
            variantDoc.BasePrefabUUID = basePrefabUuid;
            variantDoc.PropertyOverrides.push_back({
                wallNodeUuid, "MeshInstance3D", "DecalReceiverMask",
                PropertyValue::FromUInt64(0x07u), false
            });
            variantDoc.PropertyOverrides.push_back({
                probeNodeUuid, "ReflectionProbeComponent", "StorageMode",
                PropertyValue::FromString("Cubemap"), false
            });
            variantDoc.PropertyOverrides.push_back({
                decalNodeUuid, "DecalVolumeComponent", "Opacity",
                PropertyValue::FromFloat(0.90f), false
            });
            RENDER_CHECK(PrefabSerializer::SavePrefabDocument(variantDoc.SourcePath, variantDoc),
                         "Saved prefabs/M24ProbeWallVariant.kiteasset");
        }

        {
            Scene scene;
            Entity cam = scene.CreateEntityWithUUID(Kite::UUID{ 240003001ULL }, "M24MainCamera");
            cam.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.2f, 5.5f);
            auto& cc = cam.AddComponent<CameraComponent>();
            cc.Primary = true;

            Entity light = scene.CreateEntityWithUUID(Kite::UUID{ 240003002ULL }, "M24Sun");
            light.GetComponent<TransformComponent>().Rotation = glm::quat(glm::radians(glm::vec3(-40.0f, 25.0f, 0.0f)));
            light.AddComponent<DirectionalLightComponent>().Intensity = 2.0f;

            Entity floorEnt = scene.CreateEntityWithUUID(Kite::UUID{ 240003003ULL }, "NonDecalFloor");
            floorEnt.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -1.5f, 0.0f);
            floorEnt.GetComponent<TransformComponent>().Scale = glm::vec3(8.0f, 0.3f, 8.0f);
            auto& floorMesh = floorEnt.AddComponent<MeshInstance3D>();
            floorMesh.AssetPath = "builtin://cube";
            floorMesh.ReceiveDecals = false;
            floorMesh.DecalReceiverMask = 0u;
            floorEnt.AddComponent<MaterialComponent>().AssetPath = "materials/M_M24Wall.kiteasset";

            Entity octProbeEnt = scene.CreateEntityWithUUID(Kite::UUID{ 240003004ULL }, "OctahedralProbe");
            octProbeEnt.GetComponent<TransformComponent>().Translation = glm::vec3(1.5f, 0.5f, 0.0f);
            auto& octProbe = octProbeEnt.AddComponent<ReflectionProbeComponent>();
            octProbe.DynamicCapture = true;
            octProbe.CaptureMode = ReflectionProbeCaptureMode::Manual;
            octProbe.StorageMode = ReflectionProbeStorageMode::Octahedral;
            octProbe.CaptureResolution = 64u;
            octProbe.BlendDistance = 2.0f;

            Entity variantRoot = PrefabComposer::InstantiatePrefab(
                assets / "prefabs/M24ProbeWallVariant.kiteasset",
                &scene,
                nullptr,
                glm::vec3(0.0f),
                nullptr,
                nullptr);
            RENDER_CHECK(bool(variantRoot), "Instantiated M24ProbeWallVariant in scene");

            Entity editorDecalEnt = scene.CreateEntityWithUUID(Kite::UUID{ 240003005ULL }, "EditorOnlyDecalGuide");
            editorDecalEnt.SetEditorOnly(true);
            editorDecalEnt.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 2.0f, -2.1f);
            auto& edDecal = editorDecalEnt.AddComponent<DecalVolumeComponent>();
            edDecal.MaterialPath = "materials/M_M24DecalEditorOnly.kiteasset";
            edDecal.EditorOnly = true;

            RENDER_CHECK(SceneSerializer(&scene).Serialize(assets / "scenes/M24ProbeDecalShowcase.kitescene"),
                         "Serialized scenes/M24ProbeDecalShowcase.kitescene");
        }
        return true;
    }

    bool AuthorM24LayeredDecalsAndMasksFixture(const std::filesystem::path& fixtureRootInput,
                                              std::filesystem::path& outProjPath,
                                              std::filesystem::path& outAssetsDir) {
        std::error_code ec;
        std::filesystem::remove_all(fixtureRootInput, ec);
        std::filesystem::create_directories(fixtureRootInput, ec);
        RENDER_CHECK(!ec, "M24_LayeredDecalsAndMasks fixture root created");
        const std::filesystem::path fixtureRoot =
            std::filesystem::weakly_canonical(std::filesystem::absolute(fixtureRootInput, ec), ec);
        const std::filesystem::path assets = fixtureRoot / "assets";
        const std::filesystem::path projPath = fixtureRoot / "M24_LayeredDecalsAndMasks.kiteproj";
        outProjPath = projPath;
        outAssetsDir = assets;

        for (const char* sub : { "scenes", "prefabs", "materials", "textures", "anim", "raw" }) {
            std::filesystem::create_directories(assets / sub, ec);
            RENDER_CHECK(!ec, "Created M24_LayeredDecalsAndMasks subfolder");
        }

        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        {
            auto proj = Project::New(fixtureRoot);
            RENDER_CHECK(bool(proj), "Created M24_LayeredDecalsAndMasks Project");
            auto& cfg = proj->GetConfig();
            cfg.SchemaVersion = 2;
            cfg.Name = "M24_LayeredDecalsAndMasks";
            cfg.AssetDirectory = "assets";
            cfg.StartScene = "scenes/M24_LayeredDecalsAndMasks.kitescene";
            cfg.RHIBackend = "Direct3D12";
            cfg.DefaultCookProfile = "Shipping";

            ProjectCookProfileConfig shipProf;
            shipProf.Name = "Shipping";
            shipProf.MaxTextureResolution = 1024;
            shipProf.TextureCompressionPolicy = "BCn";
            shipProf.CompressionLevel = 9;
            shipProf.RejectOversizedTextures = true;
            cfg.CookProfiles = { shipProf };

            cfg.HasAuthoredRenderSettings = true;
            cfg.RenderSettings.EnableShadows = false;
            cfg.RenderSettings.EnableSkybox = true;
            cfg.RenderSettings.EnableToneMapping = true;
            cfg.RenderSettings.EnableFXAA = false;
            cfg.RenderSettings.EnableTAA = true;
            cfg.RenderSettings.EnableGTAO = false;
            cfg.RenderSettings.EnableSSR = true;
            cfg.RenderSettings.EnableBloom = false;
            cfg.RenderSettings.EnableVolumetricFog = false;
            cfg.RenderSettings.EnableDDGI = false;
            cfg.RenderSettings.MSAASamples = 1;

            ProjectSerializer ser(proj);
            RENDER_CHECK(ser.Serialize(projPath), "Serialized M24_LayeredDecalsAndMasks.kiteproj");
        }

        RENDER_CHECK(WriteSolidPngRGBA8(assets / "textures/m24_wall_albedo.png", 16, 16, { 185, 190, 200, 255 }) &&
                     WriteSolidPngRGBA8(assets / "textures/m24_wall_graph.png", 16, 16, { 70, 170, 145, 255 }) &&
                     WriteSolidPngRGBA8(assets / "textures/m24_decal_graph.png", 16, 16, { 245, 150, 40, 255 }) &&
                     WriteSolidPngRGBA8(assets / "textures/m24_decal_editor_only.png", 16, 16, { 255, 220, 40, 255 }) &&
                     WritePatternPngRGBA8(assets / "textures/m24_decal_stripes.png", 32, 32, [](uint32_t x, uint32_t y) -> std::array<uint8_t, 4> {
                         const bool inner = (x >= 4 && x < 28 && y >= 4 && y < 28);
                         const bool stripe = ((x / 4 + y / 4) % 2) == 0;
                         return inner
                             ? (stripe ? std::array<uint8_t, 4>{ 220, 40, 210, 255 } : std::array<uint8_t, 4>{ 40, 200, 235, 230 })
                             : std::array<uint8_t, 4>{ 0, 0, 0, 0 };
                     }) &&
                     WritePatternPngRGBA8(assets / "textures/m24_cutout_gate.png", 32, 32, [](uint32_t x, uint32_t y) -> std::array<uint8_t, 4> {
                         const bool solid = (((x / 8) + (y / 8)) % 2) == 0;
                         return solid ? std::array<uint8_t, 4>{ 210, 210, 215, 255 } : std::array<uint8_t, 4>{ 30, 30, 35, 0 };
                     }),
                     "Wrote M24_LayeredDecalsAndMasks textures");

        RENDER_CHECK(SaveSolidMaterial(assets / "materials/M_M24OpaqueWall.kiteasset", "M_M24OpaqueWall",
                                       { 0.78f, 0.80f, 0.84f }, { 0.0f, 0.0f, 0.0f }, "textures/m24_wall_albedo.png") &&
                     SaveSolidMaterial(assets / "materials/M_M24CutoutGate.kiteasset", "M_M24CutoutGate",
                                       { 0.90f, 0.90f, 0.92f }, { 0.0f, 0.0f, 0.0f }, "textures/m24_cutout_gate.png",
                                       SurfaceType::Cutout, 0.5f, 0.65f) &&
                     SaveSolidMaterial(assets / "materials/M_M24HeroBody.kiteasset", "M_M24HeroBody",
                                       { 0.85f, 0.85f, 0.25f }, { 0.0f, 0.0f, 0.0f }) &&
                     SaveSolidMaterial(assets / "materials/M_M24HeroAccent.kiteasset", "M_M24HeroAccent",
                                       { 0.85f, 0.25f, 0.85f }, { 0.0f, 0.0f, 0.0f }) &&
                     SaveSolidMaterial(assets / "materials/M_M24DecalBasePBR.kiteasset", "M_M24DecalBasePBR",
                                       { 0.92f, 0.22f, 0.85f }, { 0.08f, 0.02f, 0.06f }, "textures/m24_decal_stripes.png",
                                       SurfaceType::Opaque, 0.5f, 0.25f) &&
                     SaveSolidMaterial(assets / "materials/M_M24DecalEditorOnly.kiteasset", "M_M24DecalEditorOnly",
                                       { 1.0f, 0.85f, 0.1f }, { 0.4f, 0.3f, 0.0f }, "textures/m24_decal_editor_only.png") &&
                     WriteTexturedMaterialGraphAsset(assets / "materials/M_M24GraphReceiver.kiteasset",
                                                     "M_M24GraphReceiver", 24011001ULL, "textures/m24_wall_graph.png", "Opaque") &&
                     WriteTexturedMaterialGraphAsset(assets / "materials/M_M24DecalGraphLayer.kiteasset",
                                                     "M_M24DecalGraphLayer", 24011002ULL, "textures/m24_decal_graph.png", "Opaque"),
                     "Saved M24_LayeredDecalsAndMasks materials and MaterialGraphs");

        RENDER_CHECK(WriteTestSkinnedHeroAssets(assets, "materials/M_M24HeroBody.kiteasset",
                                                "materials/M_M24HeroAccent.kiteasset", "m24-layered-rig"),
                     "Authored skeletal receiver hero assets");

        {
            Scene scene;
            Entity cam = scene.CreateEntityWithUUID(Kite::UUID{ 240100001ULL }, "M24LayeredCamera");
            cam.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.35f, 6.2f);
            auto& cc = cam.AddComponent<CameraComponent>();
            cc.Primary = true;

            Entity sun = scene.CreateEntityWithUUID(Kite::UUID{ 240100002ULL }, "M24LayeredSun");
            sun.GetComponent<TransformComponent>().Rotation = glm::quat(glm::radians(glm::vec3(-38.0f, 22.0f, 0.0f)));
            sun.AddComponent<DirectionalLightComponent>().Intensity = 2.2f;

            Entity wall = scene.CreateEntityWithUUID(Kite::UUID{ 240100003ULL }, "OpaqueWall");
            wall.GetComponent<TransformComponent>().Translation = glm::vec3(-1.2f, 0.2f, -2.5f);
            wall.GetComponent<TransformComponent>().Scale = glm::vec3(3.2f, 2.8f, 0.5f);
            auto& wallMesh = wall.AddComponent<MeshInstance3D>();
            wallMesh.AssetPath = "builtin://cube";
            wallMesh.ReceiveDecals = true;
            wallMesh.DecalReceiverMask = 0x07u;
            wall.AddComponent<MaterialComponent>().AssetPath = "materials/M_M24OpaqueWall.kiteasset";

            Entity mgWall = scene.CreateEntityWithUUID(Kite::UUID{ 240100004ULL }, "GraphReceiverWall");
            mgWall.GetComponent<TransformComponent>().Translation = glm::vec3(+2.1f, 0.2f, -2.5f);
            mgWall.GetComponent<TransformComponent>().Scale = glm::vec3(2.4f, 2.8f, 0.5f);
            auto& mgMesh = mgWall.AddComponent<MeshInstance3D>();
            mgMesh.AssetPath = "builtin://cube";
            mgMesh.ReceiveDecals = true;
            mgMesh.DecalReceiverMask = 0x07u;
            mgWall.AddComponent<MaterialComponent>().AssetPath = "materials/M_M24GraphReceiver.kiteasset";

            Entity cutout = scene.CreateEntityWithUUID(Kite::UUID{ 240100005ULL }, "CutoutGate");
            cutout.GetComponent<TransformComponent>().Translation = glm::vec3(+0.4f, 0.1f, -1.6f);
            cutout.GetComponent<TransformComponent>().Scale = glm::vec3(1.6f, 2.0f, 0.2f);
            auto& cutoutMesh = cutout.AddComponent<MeshInstance3D>();
            cutoutMesh.AssetPath = "builtin://cube";
            cutoutMesh.ReceiveDecals = true;
            cutoutMesh.DecalReceiverMask = 0x03u;
            cutout.AddComponent<MaterialComponent>().AssetPath = "materials/M_M24CutoutGate.kiteasset";

            Entity floor = scene.CreateEntityWithUUID(Kite::UUID{ 240100006ULL }, "ExcludedFloor");
            floor.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, -1.5f, 0.0f);
            floor.GetComponent<TransformComponent>().Scale = glm::vec3(9.0f, 0.3f, 9.0f);
            auto& floorMesh = floor.AddComponent<MeshInstance3D>();
            floorMesh.AssetPath = "builtin://cube";
            floorMesh.ReceiveDecals = false;
            floorMesh.DecalReceiverMask = 0u;
            floor.AddComponent<MaterialComponent>().AssetPath = "materials/M_M24OpaqueWall.kiteasset";

            Entity hero = scene.CreateEntityWithUUID(Kite::UUID{ 240100007ULL }, "HeroDecalActor");
            hero.GetComponent<TransformComponent>().Translation = glm::vec3(-2.1f, 0.0f, -1.1f);
            auto& skel = hero.AddComponent<SkeletalMeshComponent>();
            skel.AssetPath = "anim/HeroCharacter.kiteasset";
            skel.SkeletonPath = "anim/SharedRig.kiteasset";
            skel.ReceiveDecals = true;
            skel.DecalReceiverMask = 0x05u;
            auto& anim = hero.AddComponent<AnimatorComponent>();
            anim.ControllerPath = "anim/HeroController.kiteasset";
            anim.Playing = true;
            anim.PlaybackSpeed = 1.0f;

            Entity octProbeEnt = scene.CreateEntityWithUUID(Kite::UUID{ 240100008ULL }, "OctahedralProbe");
            octProbeEnt.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.8f, 0.0f);
            auto& octProbe = octProbeEnt.AddComponent<ReflectionProbeComponent>();
            octProbe.DynamicCapture = true;
            octProbe.CaptureMode = ReflectionProbeCaptureMode::Manual;
            octProbe.StorageMode = ReflectionProbeStorageMode::Octahedral;
            octProbe.CaptureResolution = 64u;
            octProbe.BlendDistance = 2.5f;

            auto addDecal = [&](uint64_t id, const char* tag, const glm::vec3& pos, const glm::vec3& extents,
                                const char* matPath, int32_t sortOrder, int32_t priority, uint32_t mask,
                                DecalNormalBlendMode blendMode, bool editorOnly) {
                Entity d = scene.CreateEntityWithUUID(Kite::UUID{ id }, tag);
                d.SetEditorOnly(editorOnly);
                d.GetComponent<TransformComponent>().Translation = pos;
                auto& dv = d.AddComponent<DecalVolumeComponent>();
                dv.Enabled = true;
                dv.MaterialPath = matPath;
                dv.BoxExtents = extents;
                dv.SortOrder = sortOrder;
                dv.Priority = priority;
                dv.LayerMask = mask;
                dv.NormalBlendMode = blendMode;
                dv.Opacity = 0.90f;
                dv.EditorOnly = editorOnly;
            };

            addDecal(240100010ULL, "Decal_Layer0_BasePBR", { -0.8f, 0.2f, -2.0f }, { 1.4f, 1.4f, 1.2f },
                     "materials/M_M24DecalBasePBR.kiteasset", 1, 1, 0x01u,
                     DecalNormalBlendMode::ReorientedNormalMapping, false);
            addDecal(240100011ULL, "Decal_Layer1_TieMatGraph", { +1.4f, 0.2f, -2.0f }, { 1.6f, 1.2f, 1.4f },
                     "materials/M_M24DecalGraphLayer.kiteasset", 1, 3, 0x02u,
                     DecalNormalBlendMode::LinearBlend, false);
            addDecal(240100012ULL, "Decal_Layer2_SkelAndCutout", { -1.6f, 0.1f, -1.2f }, { 1.5f, 1.5f, 1.8f },
                     "materials/M_M24DecalBasePBR.kiteasset", 2, 5, 0x04u,
                     DecalNormalBlendMode::ReorientedNormalMapping, false);
            addDecal(240100013ULL, "Decal_ExcludedMask08", { 0.0f, 0.2f, -2.0f }, { 2.0f, 2.0f, 1.5f },
                     "materials/M_M24DecalBasePBR.kiteasset", 3, 6, 0x08u,
                     DecalNormalBlendMode::LinearBlend, false);
            addDecal(240100014ULL, "Decal_EditorOnlyHidden", { 0.0f, 2.5f, -2.0f }, { 1.0f, 1.0f, 1.0f },
                     "materials/M_M24DecalEditorOnly.kiteasset", 0, 0, 0x01u,
                     DecalNormalBlendMode::ReorientedNormalMapping, true);

            RENDER_CHECK(SceneSerializer(&scene).Serialize(assets / "scenes/M24_LayeredDecalsAndMasks.kitescene"),
                         "Serialized scenes/M24_LayeredDecalsAndMasks.kitescene");
        }
        return true;
    }

#ifdef _WIN32
    bool RunDetachedExecutable(const std::filesystem::path& exePath,
                               const std::filesystem::path& workingDir,
                               const std::string& args,
                               const std::filesystem::path& logPath,
                               uint32_t timeoutMs,
                               uint32_t& outExitCode,
                               std::string& outLogText);

    bool RunKiteCookerPackCli(const std::filesystem::path& projPath,
                              const std::filesystem::path& authoringRoot,
                              const std::filesystem::path& exportDir,
                              const std::string& backends,
                              const std::filesystem::path& derivedCacheDir,
                              const std::filesystem::path& logFile) {
        const std::filesystem::path cookerExe = std::filesystem::path(KITE_COOKER_EXE);
        RENDER_CHECK(std::filesystem::exists(cookerExe),
                     ("KiteCooker executable exists at " + PathToUtf8(cookerExe)).c_str());
        uint32_t exitCode = 1;
        std::string cookLog;
        std::string args = "pack --project \"" + PathToUtf8(projPath) + "\""
            + " --output \"" + PathToUtf8(exportDir) + "\""
            + " --profile Shipping"
            + " --backends " + backends
            + " --shaders-dir \"" + std::string(KITE_SHADER_DIR) + "\""
            + " --copy-executables"
            + " --executable-dir \"" + std::string(KITE_RUNTIME_DIR) + "\"";
        if (!derivedCacheDir.empty()) {
            args += " --derived-cache \"" + PathToUtf8(derivedCacheDir) + "\"";
        }
        RENDER_CHECK(RunDetachedExecutable(cookerExe, authoringRoot, args, logFile, 420000u, exitCode, cookLog),
                     "Executed KiteCooker CLI pack");
        RENDER_CHECK(exitCode == 0u,
                     ("KiteCooker CLI pack succeeded (exit=" + std::to_string(exitCode) + "):\n" + cookLog).c_str());
        return true;
    }
#endif

    bool VerifyM24LayeredDecalsCookCPU(const std::filesystem::path& sharedDerivedCache) {
#ifdef _WIN32
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto sandboxRoot = std::filesystem::temp_directory_path() / ("kite_m24_layered_cpu_" + stamp);
        TempDirCleanup cleanup{ sandboxRoot, false };
        AssetStateGuard assetGuard;
        JobGuard jobGuard;

        std::filesystem::path projFile;
        std::filesystem::path assetsDir;
        const auto authoringRoot = sandboxRoot / "authoring";
        const auto exportDir = sandboxRoot / "Export";
        RENDER_CHECK(AuthorM24LayeredDecalsAndMasksFixture(authoringRoot, projFile, assetsDir),
                     "Authored M24_LayeredDecalsAndMasks project");

        FileSystem::UnmountPackage();
        AssetManager::Shutdown();
        RENDER_CHECK(RunKiteCookerPackCli(projFile, authoringRoot, exportDir, "dx12,vulkan", sharedDerivedCache, sandboxRoot / "cook_cpu.log"),
                     "Cooked M24_LayeredDecalsAndMasks via KiteCooker CLI");

        Package pkg;
        std::string pkgErr;
        const auto pakPath = exportDir / "Data.kitepak";
        RENDER_CHECK(pkg.Open(pakPath, &pkgErr) && pkg.VerifyIntegrity(&pkgErr),
                     ("Opened & verified M24_LayeredDecalsAndMasks Data.kitepak: " + pkgErr).c_str());
        RENDER_CHECK(pkg.GetHeader().Version == PackageLimits::kFormatVersion, "Verified KTPK v2 version");
        RENDER_CHECK(pkg.HasEntry("materials/M_M24DecalBasePBR.kiteasset"), "M24_LayeredDecalsAndMasks packaged M_M24DecalBasePBR");
        RENDER_CHECK(pkg.HasEntry("materials/M_M24DecalGraphLayer.kiteasset"), "M24_LayeredDecalsAndMasks packaged M_M24DecalGraphLayer");
        RENDER_CHECK(pkg.HasEntry("materials/M_M24GraphReceiver.kiteasset"), "M24_LayeredDecalsAndMasks packaged M_M24GraphReceiver");
        RENDER_CHECK(pkg.HasEntry(CookManifest::CanonicalPackagePath), "M24_LayeredDecalsAndMasks packaged CookManifest");
        const std::string manifestText = ToLowerCopy(pkg.ReadEntryAsText(CookManifest::CanonicalPackagePath));
        RENDER_CHECK(manifestText.find("textures/m24_decal_stripes.png") != std::string::npos ||
                     pkg.HasEntry("textures/m24_decal_stripes.png"),
                     "M24_LayeredDecalsAndMasks packaged m24_decal_stripes texture");
        RENDER_CHECK(manifestText.find("textures/m24_decal_graph.png") != std::string::npos ||
                     pkg.HasEntry("textures/m24_decal_graph.png"),
                     "M24_LayeredDecalsAndMasks packaged m24_decal_graph texture");
        RENDER_CHECK(manifestText.find("textures/m24_cutout_gate.png") != std::string::npos ||
                     pkg.HasEntry("textures/m24_cutout_gate.png"),
                     "M24_LayeredDecalsAndMasks packaged m24_cutout_gate texture");
        RENDER_CHECK(pkg.HasEntry("anim/HeroCharacter.skelgeom"), "M24_LayeredDecalsAndMasks packaged HeroCharacter.skelgeom");
        RENDER_CHECK(!pkg.HasEntry("materials/M_M24DecalEditorOnly.kiteasset"),
                     "M24_LayeredDecalsAndMasks stripped M_M24DecalEditorOnly.kiteasset");
        RENDER_CHECK(!pkg.HasEntry("textures/m24_decal_editor_only.png"),
                     "M24_LayeredDecalsAndMasks stripped raw m24_decal_editor_only.png");
        RENDER_CHECK(manifestText.find("textures/m24_decal_editor_only.png") == std::string::npos,
                     "M24_LayeredDecalsAndMasks stripped m24_decal_editor_only.png from CookManifest");
        RENDER_CHECK(!pkg.HasEntry("raw/hero_source.fbx"),
                     "M24_LayeredDecalsAndMasks stripped raw/hero_source.fbx");
        RENDER_CHECK(!std::filesystem::exists(exportDir / "dxcompiler.dll") &&
                     !std::filesystem::exists(exportDir / "dxil.dll") &&
                     !std::filesystem::exists(exportDir / "Resources") &&
                     !std::filesystem::exists(exportDir / "assets"),
                     "Shipping Export omits DXC DLLs, loose Resources/, and loose assets/");
#endif
        return true;
    }

    bool VerifyM24PackagedRoundTripCPU(const std::filesystem::path& sharedDerivedCache) {
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto sandboxRoot = std::filesystem::temp_directory_path() / ("kite_m24_pkg_cpu_" + stamp);
        TempDirCleanup cleanup{ sandboxRoot, false };
        AssetStateGuard assetGuard;
        JobGuard jobGuard;

        std::filesystem::path projFile;
        std::filesystem::path assetsDir;
        RENDER_CHECK(AuthorM24ProbeDecalFixture(sandboxRoot / "authoring", projFile, assetsDir),
                     "Authored M24 packaged showcase project");

        // Verify loose scene round-trip preserves Prefab Variant overrides and M24 fields
        {
            Scene reloaded;
            RENDER_CHECK(SceneSerializer(&reloaded).Deserialize(assetsDir / "scenes/M24ProbeDecalShowcase.kitescene"),
                         "Deserialized loose M24ProbeDecalShowcase.kitescene");
            bool sawWallMask7 = false;
            bool sawFloorNoDecal = false;
            bool sawVariantCubemapProbe = false;
            bool sawSceneOctProbe = false;
            bool sawRuntimeDecal = false;
            for (auto entHandle : reloaded.GetRegistry().view<TagComponent>()) {
                Entity ent{ entHandle, &reloaded };
                const std::string tag = ent.GetComponent<TagComponent>().Tag;
                if (tag == "DecalWall" && ent.HasComponent<MeshInstance3D>()) {
                    const auto& m = ent.GetComponent<MeshInstance3D>();
                    sawWallMask7 = m.ReceiveDecals && m.DecalReceiverMask == 0x07u;
                } else if (tag == "NonDecalFloor" && ent.HasComponent<MeshInstance3D>()) {
                    const auto& m = ent.GetComponent<MeshInstance3D>();
                    sawFloorNoDecal = !m.ReceiveDecals && m.DecalReceiverMask == 0u;
                } else if (tag == "PrefabDynamicProbe" && ent.HasComponent<ReflectionProbeComponent>()) {
                    const auto& p = ent.GetComponent<ReflectionProbeComponent>();
                    sawVariantCubemapProbe = p.DynamicCapture && p.StorageMode == ReflectionProbeStorageMode::Cubemap && p.CaptureResolution == 64u;
                } else if (tag == "OctahedralProbe" && ent.HasComponent<ReflectionProbeComponent>()) {
                    const auto& p = ent.GetComponent<ReflectionProbeComponent>();
                    sawSceneOctProbe = p.DynamicCapture &&
                                       p.StorageMode == ReflectionProbeStorageMode::Octahedral &&
                                       p.CaptureMode == ReflectionProbeCaptureMode::Manual &&
                                       std::abs(p.BlendDistance - 2.0f) < 1e-4f;
                } else if (tag == "PrefabWallDecal" && ent.HasComponent<DecalVolumeComponent>()) {
                    const auto& d = ent.GetComponent<DecalVolumeComponent>();
                    sawRuntimeDecal = !d.EditorOnly && d.Priority == 3 && d.SortOrder == 2 &&
                                      std::abs(d.Opacity - 0.90f) < 1e-3f &&
                                      d.MaterialPath == "materials/M_M24DecalRuntime.kiteasset";
                }
            }
            RENDER_CHECK(sawWallMask7 && sawFloorNoDecal && sawVariantCubemapProbe && sawSceneOctProbe && sawRuntimeDecal,
                         "Loose .kitescene + Prefab Variant round-trip preserved StorageMode, ReceiveDecals, DecalReceiverMask, and DecalVolumeComponent overrides");
        }

        AssetLintOptions lintOpts;
        lintOpts.ProfileName = "Shipping";
        const AssetLintReport lintReport = AssetLinter::LintProject(projFile, lintOpts);
        RENDER_CHECK(lintReport.Passed(), "AssetLinter preflight passed for M24 showcase project");

        const auto exportDir = sandboxRoot / "Export";
        const CookSettings cook = MakeM24CookSettings(projFile, assetsDir, exportDir, "dx12,vulkan", sharedDerivedCache);
        const CookResult cookRes = ProjectCooker::CookProject(cook);
        RENDER_CHECK(cookRes.Success && cookRes.VerifiedPackageIntegrity,
                     ("M24 CookProject Shipping succeeded: " + cookRes.ErrorMessage).c_str());

        Package pkg;
        std::string pkgErr;
        RENDER_CHECK(pkg.Open(cookRes.PackagePath, &pkgErr) && pkg.VerifyIntegrity(&pkgErr),
                     ("Opened & verified M24 KTPK v2 Data.kitepak: " + pkgErr).c_str());
        RENDER_CHECK(pkg.GetHeader().Version == PackageLimits::kFormatVersion, "Verified M24 KTPK v2 format version");
        RENDER_CHECK(pkg.HasEntry("materials/M_M24DecalRuntime.kiteasset") &&
                     !pkg.HasEntry("materials/M_M24DecalEditorOnly.kiteasset") &&
                     !pkg.HasEntry("textures/m24_decal_editor_only.png"),
                     "M24 Cooker packaged runtime decal assets and stripped EditorOnly decal material/texture");

        const auto sceneBytes = pkg.ReadEntry("scenes/M24ProbeDecalShowcase.kitescene");
        const std::string cookedSceneText(sceneBytes.begin(), sceneBytes.end());
        Scene cookedScene;
        RENDER_CHECK(SceneSerializer(&cookedScene).DeserializeFromString(cookedSceneText),
                     "Deserialized cooked M24ProbeDecalShowcase.kitescene from KTPK v2 Data.kitepak");
        bool hasEditorOnly = false;
        bool hasOctahedral = false;
        bool hasDecalVolume = false;
        bool hasWallMask7 = false;
        for (auto entHandle : cookedScene.GetRegistry().view<TagComponent>()) {
            Entity ent{ entHandle, &cookedScene };
            if (ent.IsEditorOnly()) hasEditorOnly = true;
            const std::string tag = ent.GetComponent<TagComponent>().Tag;
            if (tag == "OctahedralProbe" && ent.HasComponent<ReflectionProbeComponent>() &&
                ent.GetComponent<ReflectionProbeComponent>().StorageMode == ReflectionProbeStorageMode::Octahedral) {
                hasOctahedral = true;
            }
            if (tag == "PrefabWallDecal" && ent.HasComponent<DecalVolumeComponent>() &&
                ent.GetComponent<DecalVolumeComponent>().Priority == 3) {
                hasDecalVolume = true;
            }
            if (tag == "DecalWall" && ent.HasComponent<MeshInstance3D>() &&
                ent.GetComponent<MeshInstance3D>().ReceiveDecals &&
                ent.GetComponent<MeshInstance3D>().DecalReceiverMask == 0x07u) {
                hasWallMask7 = true;
            }
        }
        RENDER_CHECK(!hasEditorOnly && hasOctahedral && hasDecalVolume && hasWallMask7,
                     "Packaged KTPK v2 scene stripped EditorOnly decal entity and preserved M24 StorageMode/DecalVolume/ReceiveDecals state");
        RENDER_CHECK(VerifyM24LayeredDecalsCookCPU(sharedDerivedCache), "Verified M24_LayeredDecalsAndMasks KiteCooker CPU cook");
        return true;
    }

    bool VerifyCPUAndHandoff() {
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto sandboxRoot = std::filesystem::temp_directory_path() / ("kite_m21_c21_cpu_" + stamp);
        TempDirCleanup cleanup{ sandboxRoot, false };
        AssetStateGuard assetGuard;
        JobGuard jobGuard;

        const auto srcFixture = std::filesystem::path(KITE_TEST_SOURCE_DIR) / "Tests/Fixtures/M21/IntegratedShowcase";
        const auto workProj = sandboxRoot / "authoring";
        const auto exportDir = sandboxRoot / "Export";
        const auto handoffDir = sandboxRoot / "M23_HandoffBundle";

        if (std::filesystem::is_directory(srcFixture)) {
            RENDER_CHECK(CopyDirectoryRecursiveClean(srcFixture, workProj), "Copied committed M21 IntegratedShowcase fixture");
        } else {
            RENDER_CHECK(AuthorIntegratedFixture(workProj), "Generated M21 IntegratedShowcase fixture");
        }

        const auto projFile = workProj / "M21_IntegratedShowcase.kiteproj";
        const auto assetsDir = workProj / "assets";
        FileSystem::SetAssetDirectory(assetsDir);
        AssetManager::Init(assetsDir);

        // 1. Verify Nested Prefab Variant base-update propagation + revert via PrefabComposer
        {
            const auto variantPath = assetsDir / "prefabs/VariantShowcase.kiteasset";
            const auto basePath = assetsDir / "prefabs/BaseProp.kiteasset";
            PrefabDocument baseDoc = PrefabSerializer::LoadPrefabDocument(basePath);
            RENDER_CHECK(baseDoc.IsValid && !baseDoc.RootNode.Children.empty(), "Loaded BaseProp for propagation test");
            if (auto* xf = baseDoc.RootNode.Children[0].FindComponent("TransformComponent")) {
                xf->Properties["Translation"] = PropertyValue::FromVec3(glm::vec3(0.0f, 0.55f, 0.0f));
            }
            baseDoc.RootNode.Children[0].Transform.Translation.y = 0.55f;
            RENDER_CHECK(PrefabSerializer::SavePrefabDocument(basePath, baseDoc), "Updated BaseProp translation");

            ComposedPrefabResult composed;
            RENDER_CHECK(PrefabComposer::ComposeFromFile(variantPath, composed) && composed.IsOk(),
                         ("Recomposed 3-level VariantShowcase after BaseProp edit: " + composed.ErrorMessage).c_str());

            bool foundUpdatedBaseChild = false;
            std::function<void(const PrefabNode&)> scan = [&](const PrefabNode& n) {
                if (n.Tag == "BeaconMesh" && std::abs(n.Transform.Translation.y - 0.55f) < 1e-4f) {
                    foundUpdatedBaseChild = true;
                }
                for (const auto& c : n.Children) scan(c);
            };
            scan(composed.ComposedDocument.RootNode);
            RENDER_CHECK(foundUpdatedBaseChild, "BaseProp edit propagated cleanly through NestedAnchor -> VariantShowcase");

            // Restore original value before linting/cooking
            if (auto* xf = baseDoc.RootNode.Children[0].FindComponent("TransformComponent")) {
                xf->Properties["Translation"] = PropertyValue::FromVec3(glm::vec3(0.0f, 0.35f, 0.0f));
            }
            baseDoc.RootNode.Children[0].Transform.Translation.y = 0.35f;
            RENDER_CHECK(PrefabSerializer::SavePrefabDocument(basePath, baseDoc), "Restored BaseProp translation");
        }

        // 2. Headless AssetLinter (Shipping profile) passes with 0 errors and produces JSON v1 report
        AssetLintOptions lintOpts;
        lintOpts.ProfileName = "Shipping";
        const AssetLintReport lintReport = AssetLinter::LintProject(projFile, lintOpts);
        RENDER_CHECK(lintReport.Passed() && lintReport.ErrorCount == 0,
                     ("AssetLinter Shipping report passed cleanly:\n" + lintReport.FormatText()).c_str());
        const std::string lintJson = lintReport.FormatJsonV1();
        RENDER_CHECK(FileSystem::WriteTextFileAtomically(handoffDir / "AssetLintReport.json", lintJson),
                     "Saved M23 handoff AssetLintReport.json");

        // 3. Cook Shipping Export
        CookSettings cook;
        cook.ProjectPath = projFile;
        cook.AssetDirectory = assetsDir;
        cook.OutputDirectory = exportDir;
        cook.PackageName = "Data.kitepak";
        cook.Profile = CookProfile::Shipping;
        cook.TargetBackends = "dx12,vulkan";
        cook.BakeMeshesToBinary = true;
        cook.CookTextures = true;
        cook.StripRawCookedTextures = true;
        cook.IncludeShaders = true;
        cook.PrewarmShaders = true;
        cook.ShaderDirectory = KITE_SHADER_DIR;
        cook.ExecutableDirectory = KITE_RUNTIME_DIR;
        cook.CopyExecutables = true;
        cook.RequireScriptsDll = false;
        cook.RunAssetLintPreflight = true;
        cook.DerivedCacheDirectory = sandboxRoot / "SharedDerivedCache";

        const CookResult cookRes = ProjectCooker::CookProject(cook);
        RENDER_CHECK(cookRes.Success && cookRes.VerifiedPackageIntegrity && cookRes.VerifiedRuntimeContent,
                     ("ProjectCooker Shipping export succeeded: " + cookRes.ErrorMessage).c_str());

        // 4. Inspect Data.kitepak for EditorOnly stripping, shared retention, KTDC v3 BASE & CookManifest
        Package pkg;
        RENDER_CHECK(pkg.Open(cookRes.PackagePath), "Open cooked Data.kitepak");
        RENDER_CHECK(pkg.VerifyIntegrity(), "Package::VerifyIntegrity passed");

        const std::string cookedScene = pkg.ReadEntryAsText("scenes/IntegratedShowcase.kitescene");
        RENDER_CHECK(!cookedScene.empty(), "Read cooked IntegratedShowcase.kitescene");
        RENDER_CHECK(cookedScene.find("SceneEditorOnlyRoot") == std::string::npos &&
                     cookedScene.find("SceneEditorOnlySharedChild") == std::string::npos &&
                     cookedScene.find("EditorOnly: true") == std::string::npos,
                     "Cooked scene stripped all EditorOnly subtrees completely");

        const std::string cookedBasePrefab = pkg.ReadEntryAsText("prefabs/BaseProp.kiteasset");
        RENDER_CHECK(!cookedBasePrefab.empty() &&
                     cookedBasePrefab.find("PrefabEditorGizmo") == std::string::npos &&
                     cookedBasePrefab.find("EditorOnly: true") == std::string::npos,
                     "Cooked prefab stripped EditorOnly child node cleanly");

        RENDER_CHECK(!pkg.HasEntry("textures/editor_only_prefab_guide.png") &&
                     !pkg.HasEntry("textures/editor_only_scene_guide.png") &&
                     !pkg.HasEntry("textures/vfx_editor_guide.png") &&
                     !pkg.HasEntry("raw/hero_source.fbx") &&
                     !pkg.HasEntry("anim/HeroRetarget.kiteasset"),
                     "Excluded EditorOnly textures, raw FBX, and RetargetProfile absent from Data.kitepak");

        RENDER_CHECK(pkg.HasEntry("fonts/HudRoboto.ttf") &&
                     pkg.HasEntry("anim/HeroCharacter.skelgeom") &&
                     pkg.HasEntry("vfx/MultiShowcaseVFX.kiteasset") &&
                     pkg.HasEntry(CookManifest::CanonicalPackagePath) &&
                     pkg.HasEntry("meshes/.cache/beacon_pillar.kitebin"),
                     "All required runtime assets, CookManifest, and baked .kitebin present in Data.kitepak");

        const std::vector<uint8_t> binBytes = pkg.ReadEntry("meshes/.cache/beacon_pillar.kitebin");
        KiteMeshSource decodedMesh;
        KiteBinaryLoadDiagnostics binDiag;
        RENDER_CHECK(AssetSerializer::DeserializeKiteBinaryFromMemory(binBytes, decodedMesh, &binDiag) &&
                     binDiag.FormatVersion == AssetSerializer::KITEBIN_BASE_SCHEMA_VERSION &&
                     !decodedMesh.Vertices.empty(),
                     "Cooked .kitebin KTDC v3 BASE decodes cleanly for M23 handoff");

        const std::string manifestText = ToLowerCopy(pkg.ReadEntryAsText(CookManifest::CanonicalPackagePath));
        RENDER_CHECK(manifestText.find("textures/beacon_albedo.png") != std::string::npos &&
                     manifestText.find("textures/hudbadge.png") != std::string::npos,
                     "Shared beacon_albedo.png and HudBadge.png retained cleanly in CookManifest");
        pkg.Close();

        // 5. Emit & validate M23 handoff bundle manifest
        const std::string pakSha = SHA256Hasher::ComputeFile(cookRes.PackagePath).ToHex();
        const std::string receiptSha = SHA256Hasher::ComputeFile(cookRes.ReceiptPath).ToHex();
        const std::string lintSha = SHA256Hasher::ComputeString(lintJson).ToHex();
        std::ostringstream handoffJson;
        handoffJson << "{\n"
                    << "  \"schemaVersion\": 1,\n"
                    << "  \"fixture\": \"Tests/Fixtures/M21/IntegratedShowcase\",\n"
                    << "  \"packageSHA256\": \"" << pakSha << "\",\n"
                    << "  \"receiptSHA256\": \"" << receiptSha << "\",\n"
                    << "  \"linterJsonSHA256\": \"" << lintSha << "\",\n"
                    << "  \"kitebinBaseVerified\": true,\n"
                    << "  \"editorOnlyEntityCount\": 0,\n"
                    << "  \"editorOnlyAssetCount\": 0\n"
                    << "}\n";
        RENDER_CHECK(FileSystem::WriteTextFileAtomically(handoffDir / "M23HandoffManifest.json", handoffJson.str()),
                     "Wrote M23HandoffManifest.json");
        RENDER_CHECK(VerifyM24PackagedRoundTripCPU(sandboxRoot / "SharedDerivedCache"), "Verified M24 probe/decal CPU & KTPK v2 round-trip");
        return true;
    }

#ifdef _WIN32
    bool RunDetachedExecutable(const std::filesystem::path& exePath,
                               const std::filesystem::path& workingDir,
                               const std::string& args,
                               const std::filesystem::path& logPath,
                               uint32_t timeoutMs,
                               uint32_t& outExitCode,
                               std::string& outLogText) {
        std::error_code ec;
        std::filesystem::create_directories(logPath.parent_path(), ec);

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE hLog = CreateFileW(logPath.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                  &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        RENDER_CHECK(hLog != INVALID_HANDLE_VALUE, "Created child log file handle");

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = hLog;
        si.hStdError = hLog;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

        PROCESS_INFORMATION pi{};
        std::wstring cmdLine = L"\"" + exePath.wstring() + L"\"";
        if (!args.empty()) {
            cmdLine += L" " + PathFromUtf8(args).wstring();
        }
        std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
        cmdBuf.push_back(L'\0');

        const std::wstring wCwd = workingDir.wstring();
        const BOOL ok = CreateProcessW(
            nullptr, cmdBuf.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW, nullptr, wCwd.c_str(), &si, &pi);
        if (!ok) {
            CloseHandle(hLog);
            std::cerr << "CreateProcessW failed with Win32 error " << GetLastError() << "\n";
            return false;
        }

        DWORD remainingMs = timeoutMs;
        DWORD elapsedMs = 0u;
        DWORD waitRes = WAIT_TIMEOUT;
        while (remainingMs > 0u) {
            const DWORD sliceMs = std::min<DWORD>(remainingMs, 15000u);
            waitRes = WaitForSingleObject(pi.hProcess, sliceMs);
            if (waitRes != WAIT_TIMEOUT) {
                break;
            }
            elapsedMs += sliceMs;
            remainingMs -= sliceMs;
            std::cout << "[PackagedProduct] awaiting " << PathToUtf8(exePath.filename())
                      << " (" << (elapsedMs / 1000u) << "s)...\n" << std::flush;
        }
        if (waitRes == WAIT_TIMEOUT) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 5000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            CloseHandle(hLog);
            return false;
        }

        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        outExitCode = static_cast<uint32_t>(code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(hLog);
        outLogText = ReadWholeText(logPath);
        return true;
    }

    std::vector<std::string> SplitLines(const std::string& text) {
        std::vector<std::string> lines;
        std::istringstream ss(text);
        std::string line;
        while (std::getline(ss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) lines.push_back(line);
        }
        return lines;
    }

    bool VerifyParityAndPixels(const std::filesystem::path& looseTracePath,
                               const std::filesystem::path& pakTracePath,
                               const std::filesystem::path& loosePngPath,
                               const std::filesystem::path& pakPngPath,
                               const std::string& mode) {
        const auto looseLines = SplitLines(ReadWholeText(looseTracePath));
        const auto pakLines = SplitLines(ReadWholeText(pakTracePath));
        RENDER_CHECK(!looseLines.empty() && looseLines.size() == pakLines.size(),
                     ("Loose vs packaged trace line count mismatch (loose=" +
                      std::to_string(looseLines.size()) + ", pak=" + std::to_string(pakLines.size()) + ")").c_str());

        bool sawZeroPakLoadedEd = false;
        bool sawZeroPakRuntimeEd = false;
        bool sawPositiveLooseLoadedEd = false;
        bool sawUiVerified = false;
        bool sawVfxAlive = false;
        float firstBoneY = 0.0f;
        float lastBoneY = 0.0f;
        bool hasFirstBoneY = false;

        for (size_t i = 0; i < looseLines.size(); ++i) {
            const std::string& l = looseLines[i];
            const std::string& p = pakLines[i];
            if (l.rfind("mode=", 0) == 0) {
                RENDER_CHECK(l == "mode=loose" && p == "mode=packaged", "Mode trace header verified");
                continue;
            }
            if (l.rfind("strict_package_mode=", 0) == 0) {
                RENDER_CHECK(l == "strict_package_mode=0" && p == "strict_package_mode=1",
                             "Strict package mode trace header verified");
                continue;
            }
            if (l.rfind("loaded_editor_only=", 0) == 0) {
                sawPositiveLooseLoadedEd = (l != "loaded_editor_only=0");
                sawZeroPakLoadedEd = (p == "loaded_editor_only=0");
                continue;
            }
            if (l.rfind("runtime_editor_only=", 0) == 0) {
                sawZeroPakRuntimeEd = (l == "runtime_editor_only=0" && p == "runtime_editor_only=0");
                continue;
            }
            if (l != p) {
                std::cerr << "[PARITY MISMATCH] line " << i << ":\n  loose: " << l << "\n  pak:   " << p << "\n";
                return false;
            }
            if (p.find("ui_verified=1") != std::string::npos && p.find("ui_actions=2") != std::string::npos) {
                sawUiVerified = true;
            }
            if (p.rfind("vfx ", 0) == 0 && p.find("emitters=2") != std::string::npos) {
                const auto pos = p.find("alive=");
                if (pos != std::string::npos && std::stoul(p.substr(pos + 6)) > 0) {
                    sawVfxAlive = true;
                }
            }
            if (p.rfind("anim ", 0) == 0) {
                const auto pos = p.find("bone1_y=");
                if (pos != std::string::npos) {
                    const float y = std::stof(p.substr(pos + 8));
                    if (!hasFirstBoneY) {
                        firstBoneY = y;
                        hasFirstBoneY = true;
                    }
                    lastBoneY = y;
                }
            }
        }

        RENDER_CHECK(sawPositiveLooseLoadedEd && sawZeroPakLoadedEd && sawZeroPakRuntimeEd,
                     "EditorOnly entity count is 0 in cooked pak and runtime scene");
        RENDER_CHECK(sawUiVerified, "Canvas HUD pointer + keyboard verification actions executed");
        RENDER_CHECK(sawVfxAlive, "Multi-emitter VFX maintained > 0 active particles");
        RENDER_CHECK(hasFirstBoneY && std::abs(lastBoneY - firstBoneY) > 0.05f,
                     "Skinned character animated bone translation progressed across fixed ticks");

        const ImageSourceData looseImg = LoadImageSource(loosePngPath);
        const ImageSourceData pakImg = LoadImageSource(pakPngPath);
        RENDER_CHECK(looseImg.Error.empty() && pakImg.Error.empty() &&
                     looseImg.Image && pakImg.Image &&
                     !looseImg.Image->Mips.empty() && !pakImg.Image->Mips.empty(),
                     "Loaded loose and packaged golden PNG captures");

        const auto& lm = looseImg.Image->Mips[0];
        const auto& pm = pakImg.Image->Mips[0];
        RENDER_CHECK(lm.Width == pm.Width && lm.Height == pm.Height && lm.Width > 100 && lm.Height > 100,
                     "Loose vs packaged golden frames have matching non-empty dimensions");

        double absDiffSum = 0.0;
        const size_t totalPixels = size_t(lm.Width) * lm.Height;
        size_t heroPixels = 0;
        size_t heroBodyPixels = 0;
        size_t heroAccentPixels = 0;
        size_t beaconPixels = 0;
        size_t vfxRedPixels = 0;
        size_t vfxCyanPixels = 0;
        size_t hudNonBgPixels = 0;

        for (uint32_t y = 0; y < pm.Height; ++y) {
            for (uint32_t x = 0; x < pm.Width; ++x) {
                const size_t idx = (size_t(y) * pm.Width + x) * 4u;
                for (int c = 0; c < 3; ++c) {
                    absDiffSum += std::abs(int(lm.Pixels[idx + c]) - int(pm.Pixels[idx + c]));
                }
                const uint8_t r = pm.Pixels[idx + 0];
                const uint8_t g = pm.Pixels[idx + 1];
                const uint8_t b = pm.Pixels[idx + 2];
                const float u = static_cast<float>(x) / static_cast<float>(pm.Width);
                const float v = static_cast<float>(y) / static_cast<float>(pm.Height);
                if (v < 0.14f && (r > 120 || g > 120 || b > 120)) ++hudNonBgPixels;
                if (u >= 0.18f && u <= 0.45f && v >= 0.18f && v <= 0.80f) {
                    if (mode == "opengl") {
                        if (b > 160 && g > 130 && int(b) - int(r) > 40) ++heroPixels;
                    } else {
                        if (r > 180 && g > 180 && int(r) - int(b) > 50 && int(g) - int(b) > 50) ++heroBodyPixels;
                        if (r > 180 && b > 180 && int(r) - int(g) > 40 && int(b) - int(g) > 40) ++heroAccentPixels;
                        heroPixels = heroBodyPixels + heroAccentPixels;
                    }
                }
                if (u >= 0.38f && u <= 0.62f && v >= 0.18f && v <= 0.85f && g > 100) ++beaconPixels;
                if (u >= 0.55f && v >= 0.18f && v <= 0.85f && r > 140 && g < 110 && b < 110) ++vfxRedPixels;
                if (u >= 0.55f && v >= 0.18f && v <= 0.85f && b > 130 && g > 100 && r < 110) ++vfxCyanPixels;
            }
        }
        const double meanRgbDiff = absDiffSum / static_cast<double>(totalPixels * 3u);
        std::cout << "  [PackagedProduct " << mode << "] meanRgbDiff=" << meanRgbDiff
                  << " hud=" << hudNonBgPixels << " hero=" << heroPixels
                  << " heroBody=" << heroBodyPixels << " heroAccent=" << heroAccentPixels
                  << " beacon=" << beaconPixels << " vfxRed=" << vfxRedPixels
                  << " vfxCyan=" << vfxCyanPixels << "\n";

        RENDER_CHECK(meanRgbDiff <= 12.0, "Loose vs packaged golden frame mean RGB diff within tolerance");
        RENDER_CHECK(hudNonBgPixels > 50, "Packaged golden frame rendered top HUD bar");
        RENDER_CHECK(heroPixels > 50, "Packaged golden frame rendered animated skinned character");
        if (mode != "opengl") {
            RENDER_CHECK(heroBodyPixels > 50 && heroAccentPixels > 50,
                         "Packaged native golden frame rendered both HeroActor material slots");
        }
        RENDER_CHECK(beaconPixels > 50, "Packaged golden frame rendered nested prefab beacon");
        RENDER_CHECK(vfxRedPixels > 20 && vfxCyanPixels > 20,
                     "Packaged golden frame rendered both VFX red and cyan emitters");
        return true;
    }

    bool VerifyM24PackagedRuntimeParity(const std::string& mode, const std::filesystem::path& sharedDerivedCache) {
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto sandboxRoot = std::filesystem::temp_directory_path() / ("kite_m24_pkg_" + mode + "_" + stamp);
        TempDirCleanup cleanup{ sandboxRoot, false };
        AssetStateGuard assetGuard;
        JobGuard jobGuard;

        std::filesystem::path projPath;
        std::filesystem::path assetsDir;
        const auto authoringRoot = sandboxRoot / "authoring";
        const auto exportDir = sandboxRoot / "Export";
        RENDER_CHECK(AuthorM24ProbeDecalFixture(authoringRoot, projPath, assetsDir),
                     "Authored M24 runtime parity fixture");

        const CookSettings cook = MakeM24CookSettings(projPath, assetsDir, exportDir, mode, sharedDerivedCache);
        const CookResult cookRes = ProjectCooker::CookProject(cook);
        RENDER_CHECK(cookRes.Success && cookRes.VerifiedPackageIntegrity && cookRes.VerifiedRuntimeContent,
                     ("M24 CookProject [" + mode + "] succeeded: " + cookRes.ErrorMessage).c_str());

        std::string rhiArg = mode;
        std::string expectedBackend = mode;
        if (mode == "dx12") expectedBackend = "Direct3D 12";
        else if (mode == "vulkan") expectedBackend = "Vulkan";
        else if (mode == "opengl") expectedBackend = "OpenGL";

        const std::filesystem::path looseRuntimeExe = std::filesystem::path(KITE_RUNTIME_DIR) / "KiteRuntime.exe";
        const std::filesystem::path pakRuntimeExe = exportDir / "KiteRuntime.exe";
        const std::filesystem::path loosePng = sandboxRoot / "m24_loose.png";
        const std::filesystem::path pakPng = sandboxRoot / "m24_pak.png";
        const std::filesystem::path looseTrace = sandboxRoot / "m24_loose.trace.txt";
        const std::filesystem::path pakTrace = sandboxRoot / "m24_pak.trace.txt";

        {
            uint32_t exitCode = 1;
            std::string log;
            std::string args = "--project=\"" + PathToUtf8(projPath) + "\""
                + " --rhi=" + rhiArg + " --no-fallback --frames=8 --fixed-step-dt=0.016666667"
                + " --capture-frame=\"" + PathToUtf8(loosePng) + "\""
                + " --trace-out=\"" + PathToUtf8(looseTrace) + "\"";
            if (mode != "opengl") args += " --rhi-validation";
            RENDER_CHECK(RunDetachedExecutable(looseRuntimeExe, std::filesystem::path(KITE_TEST_SOURCE_DIR), args, sandboxRoot / "m24_loose.log", 240000u, exitCode, log),
                         "Executed M24 loose KiteRuntime run");
            RENDER_CHECK(exitCode == 0u && log.find("[NRI Error]") == std::string::npos &&
                         log.find("RHI Active Backend: " + expectedBackend) != std::string::npos,
                         ("M24 loose run [" + mode + "] exitCode=" + std::to_string(exitCode) + " zero [NRI Error]:\n" + log).c_str());
        }

        {
            std::error_code rmEc;
            std::filesystem::remove_all(authoringRoot, rmEc);
            RENDER_CHECK(!std::filesystem::exists(authoringRoot), "Removed M24 authoring tree before packaged run");
        }

        {
            uint32_t exitCode = 1;
            std::string log;
            std::string args = "--rhi=" + rhiArg + " --no-fallback --frames=8 --fixed-step-dt=0.016666667"
                + " --capture-frame=\"" + PathToUtf8(pakPng) + "\""
                + " --trace-out=\"" + PathToUtf8(pakTrace) + "\"";
            if (mode != "opengl") args += " --rhi-validation --require-prewarmed-shaders";
            RENDER_CHECK(RunDetachedExecutable(pakRuntimeExe, exportDir, args, sandboxRoot / "m24_pak.log", 120000u, exitCode, log),
                         "Executed M24 packaged KiteRuntime run");
            RENDER_CHECK(exitCode == 0u && log.find("[NRI Error]") == std::string::npos &&
                         log.find("RHI Active Backend: " + expectedBackend) != std::string::npos,
                         ("M24 packaged run [" + mode + "] exitCode=" + std::to_string(exitCode) + " zero [NRI Error]:\n" + log).c_str());
            if (mode != "opengl") {
                RENDER_CHECK(log.find("Runtime frames presented: 8") != std::string::npos &&
                             log.find("dxc=0 initialized=0") != std::string::npos &&
                             log.find("Runtime shader cache stats: hits=0 ") == std::string::npos,
                             "M24 native packaged run used prewarmed shaders with zero DXC");
            }
        }

        const auto looseLines = SplitLines(ReadWholeText(looseTrace));
        const auto pakLines = SplitLines(ReadWholeText(pakTrace));
        RENDER_CHECK(!looseLines.empty() && looseLines.size() == pakLines.size(),
                     "M24 loose vs packaged trace line counts match");
        bool sawPositiveLooseLoadedEd = false;
        bool sawZeroPakLoadedEd = false;
        bool sawZeroRuntimeEd = false;
        for (size_t i = 0; i < looseLines.size(); ++i) {
            const auto& l = looseLines[i];
            const auto& p = pakLines[i];
            if (l.rfind("mode=", 0) == 0 || l.rfind("strict_package_mode=", 0) == 0) continue;
            if (l.rfind("loaded_editor_only=", 0) == 0) {
                sawPositiveLooseLoadedEd = (l != "loaded_editor_only=0");
                sawZeroPakLoadedEd = (p == "loaded_editor_only=0");
                continue;
            }
            if (l.rfind("runtime_editor_only=", 0) == 0) {
                sawZeroRuntimeEd = (l == "runtime_editor_only=0" && p == "runtime_editor_only=0");
                continue;
            }
            RENDER_CHECK(l == p, ("M24 runtime trace parity mismatch:\n  loose: " + l + "\n  pak:   " + p).c_str());
        }
        RENDER_CHECK(sawPositiveLooseLoadedEd && sawZeroPakLoadedEd && sawZeroRuntimeEd,
                     "M24 packaged KTPK v2 runtime pruned EditorOnly decal entities cleanly");

        const ImageSourceData looseImg = LoadImageSource(loosePng);
        const ImageSourceData pakImg = LoadImageSource(pakPng);
        RENDER_CHECK(looseImg.Error.empty() && pakImg.Error.empty() &&
                     looseImg.Image && pakImg.Image &&
                     !looseImg.Image->Mips.empty() && !pakImg.Image->Mips.empty(),
                     "Loaded M24 loose and packaged golden PNG captures");
        const auto& lm = looseImg.Image->Mips[0];
        const auto& pm = pakImg.Image->Mips[0];
        RENDER_CHECK(lm.Width == pm.Width && lm.Height == pm.Height && lm.Width > 100 && lm.Height > 100,
                     "M24 loose and packaged frames have matching valid dimensions");

        double absDiffSum = 0.0;
        const size_t totalPixels = size_t(lm.Width) * lm.Height;
        for (size_t idx = 0; idx < totalPixels; ++idx) {
            const size_t off = idx * 4;
            absDiffSum += std::abs(int(lm.Pixels[off + 0]) - int(pm.Pixels[off + 0]));
            absDiffSum += std::abs(int(lm.Pixels[off + 1]) - int(pm.Pixels[off + 1]));
            absDiffSum += std::abs(int(lm.Pixels[off + 2]) - int(pm.Pixels[off + 2]));
        }
        const double meanRgbDiff = absDiffSum / double(totalPixels * 3);
        RENDER_CHECK(meanRgbDiff <= 12.0, "M24 loose vs packaged golden frame mean RGB diff within tolerance");
        return true;
    }

    bool VerifyM24LayeredDecalsRuntimeParity(const std::string& mode, const std::filesystem::path& sharedDerivedCache) {
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto sandboxRoot = std::filesystem::temp_directory_path() / ("kite_m24_layered_rt_" + mode + "_" + stamp);
        TempDirCleanup cleanup{ sandboxRoot, false };
        AssetStateGuard assetGuard;
        JobGuard jobGuard;

        std::filesystem::path projPath;
        std::filesystem::path assetsDir;
        const auto authoringRoot = sandboxRoot / "authoring";
        const auto exportDir = sandboxRoot / "Export";
        RENDER_CHECK(AuthorM24LayeredDecalsAndMasksFixture(authoringRoot, projPath, assetsDir),
                     "Authored M24_LayeredDecalsAndMasks fixture");

        FileSystem::UnmountPackage();
        AssetManager::Shutdown();
        RENDER_CHECK(RunKiteCookerPackCli(projPath, authoringRoot, exportDir, mode, sharedDerivedCache, sandboxRoot / "cook_cli.log"),
                     ("Cooked M24_LayeredDecalsAndMasks [" + mode + "] via KiteCooker CLI").c_str());

        RENDER_CHECK(!std::filesystem::exists(exportDir / "dxcompiler.dll") &&
                     !std::filesystem::exists(exportDir / "dxil.dll") &&
                     !std::filesystem::exists(exportDir / "Resources") &&
                     !std::filesystem::exists(exportDir / "assets"),
                     "Layered decals Export omits DXC DLLs, Resources/, and loose assets/");

        std::string rhiArg = mode;
        std::string expectedBackend = mode;
        if (mode == "dx12") expectedBackend = "Direct3D 12";
        else if (mode == "vulkan") expectedBackend = "Vulkan";
        else if (mode == "opengl") expectedBackend = "OpenGL";

        const std::filesystem::path looseRuntimeExe = std::filesystem::path(KITE_RUNTIME_DIR) / "KiteRuntime.exe";
        const std::filesystem::path pakRuntimeExe = exportDir / "KiteRuntime.exe";
        const std::filesystem::path loosePng = sandboxRoot / "layered_loose.png";
        const std::filesystem::path pakPng = sandboxRoot / "layered_pak.png";
        const std::filesystem::path looseTrace = sandboxRoot / "layered_loose.trace.txt";
        const std::filesystem::path pakTrace = sandboxRoot / "layered_pak.trace.txt";

        {
            uint32_t exitCode = 1;
            std::string log;
            std::string args = "--project=\"" + PathToUtf8(projPath) + "\""
                + " --rhi=" + rhiArg + " --no-fallback --frames=8 --fixed-step-dt=0.016666667"
                + " --capture-frame=\"" + PathToUtf8(loosePng) + "\""
                + " --trace-out=\"" + PathToUtf8(looseTrace) + "\"";
            if (mode != "opengl") args += " --rhi-validation";
            RENDER_CHECK(RunDetachedExecutable(looseRuntimeExe, std::filesystem::path(KITE_TEST_SOURCE_DIR), args,
                                               sandboxRoot / "layered_loose.log", 240000u, exitCode, log),
                         "Executed M24_LayeredDecalsAndMasks loose KiteRuntime run");
            RENDER_CHECK(exitCode == 0u && log.find("[NRI Error]") == std::string::npos &&
                         log.find("RHI Active Backend: " + expectedBackend) != std::string::npos,
                         ("Layered loose run [" + mode + "] exitCode=" + std::to_string(exitCode) + ":\n" + log).c_str());
        }

        {
            std::error_code rmEc;
            std::filesystem::remove_all(authoringRoot, rmEc);
            RENDER_CHECK(!std::filesystem::exists(authoringRoot),
                         "Deleted authoring tree completely before packaged M24_LayeredDecalsAndMasks launch");
        }

        {
            uint32_t exitCode = 1;
            std::string log;
            std::string args = "--rhi=" + rhiArg + " --no-fallback --frames=8 --fixed-step-dt=0.016666667"
                + " --capture-frame=\"" + PathToUtf8(pakPng) + "\""
                + " --trace-out=\"" + PathToUtf8(pakTrace) + "\"";
            if (mode != "opengl") args += " --rhi-validation --require-prewarmed-shaders";
            RENDER_CHECK(RunDetachedExecutable(pakRuntimeExe, exportDir, args,
                                               sandboxRoot / "layered_pak.log", 120000u, exitCode, log),
                         "Executed M24_LayeredDecalsAndMasks packaged KiteRuntime run");
            RENDER_CHECK(exitCode == 0u && log.find("[NRI Error]") == std::string::npos &&
                         log.find("RHI Active Backend: " + expectedBackend) != std::string::npos,
                         ("Layered packaged run [" + mode + "] exitCode=" + std::to_string(exitCode) + ":\n" + log).c_str());
            if (mode != "opengl") {
                RENDER_CHECK(log.find("Runtime frames presented: 8") != std::string::npos &&
                             log.find("dxc=0 initialized=0") != std::string::npos &&
                             log.find("Runtime shader cache stats: hits=0 ") == std::string::npos,
                             "Packaged M24_LayeredDecalsAndMasks ran 100% from prewarmed .kiteshader with zero DXC");
            }
        }

        const auto looseLines = SplitLines(ReadWholeText(looseTrace));
        const auto pakLines = SplitLines(ReadWholeText(pakTrace));
        RENDER_CHECK(!looseLines.empty() && looseLines.size() == pakLines.size(),
                     "Layered loose vs packaged trace line counts match");
        bool sawPositiveLooseLoadedEd = false;
        bool sawZeroPakLoadedEd = false;
        bool sawZeroRuntimeEd = false;
        for (size_t i = 0; i < looseLines.size(); ++i) {
            const auto& l = looseLines[i];
            const auto& p = pakLines[i];
            if (l.rfind("mode=", 0) == 0 || l.rfind("strict_package_mode=", 0) == 0) continue;
            if (l.rfind("loaded_editor_only=", 0) == 0) {
                sawPositiveLooseLoadedEd = (l != "loaded_editor_only=0");
                sawZeroPakLoadedEd = (p == "loaded_editor_only=0");
                continue;
            }
            if (l.rfind("runtime_editor_only=", 0) == 0) {
                sawZeroRuntimeEd = (l == "runtime_editor_only=0" && p == "runtime_editor_only=0");
                continue;
            }
            RENDER_CHECK(l == p, ("Layered trace parity mismatch:\n  loose: " + l + "\n  pak:   " + p).c_str());
        }
        RENDER_CHECK(sawPositiveLooseLoadedEd && sawZeroPakLoadedEd && sawZeroRuntimeEd,
                     "Packaged M24_LayeredDecalsAndMasks pruned EditorOnly decal entities cleanly");

        const ImageSourceData looseImg = LoadImageSource(loosePng);
        const ImageSourceData pakImg = LoadImageSource(pakPng);
        RENDER_CHECK(looseImg.Error.empty() && pakImg.Error.empty() &&
                     looseImg.Image && pakImg.Image &&
                     !looseImg.Image->Mips.empty() && !pakImg.Image->Mips.empty(),
                     "Loaded M24_LayeredDecalsAndMasks loose and packaged PNG captures");
        const auto& lm = looseImg.Image->Mips[0];
        const auto& pm = pakImg.Image->Mips[0];
        RENDER_CHECK(lm.Width == pm.Width && lm.Height == pm.Height && lm.Width > 100 && lm.Height > 100,
                     "Layered loose vs packaged PNG dimensions match");

        double absDiffSum = 0.0;
        double sqDiffSum = 0.0;
        const size_t totalPixels = size_t(lm.Width) * lm.Height;
        for (size_t idx = 0; idx < totalPixels; ++idx) {
            const size_t off = idx * 4;
            for (size_t c = 0; c < 3; ++c) {
                const double d = double(int(lm.Pixels[off + c]) - int(pm.Pixels[off + c]));
                absDiffSum += std::abs(d);
                sqDiffSum += d * d;
            }
        }
        const double meanRgbDiff = absDiffSum / double(totalPixels * 3);
        const double mse = sqDiffSum / double(totalPixels * 3);
        const double psnr = (mse <= 1e-12) ? 99.0 : (10.0 * std::log10((255.0 * 255.0) / mse));
        std::cout << "  [M24_LayeredDecalsAndMasks " << mode << "] meanRgbDiff=" << meanRgbDiff
                  << " psnr=" << psnr << " dB\n";
        RENDER_CHECK(meanRgbDiff <= 12.0 && psnr >= 40.0,
                     "M24_LayeredDecalsAndMasks loose vs packaged frame PSNR >= 40.0 dB and mean RGB diff <= 12.0");
        return true;
    }
#endif

    bool RunBackendParity(const std::string& mode) {
#ifdef _WIN32
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto sandboxRoot = std::filesystem::temp_directory_path() / ("kite_m21_c21_" + mode + "_" + stamp);
        TempDirCleanup cleanup{ sandboxRoot, false };
        AssetStateGuard assetGuard;
        JobGuard jobGuard;

        const auto srcFixture = std::filesystem::path(KITE_TEST_SOURCE_DIR) / "Tests/Fixtures/M21/IntegratedShowcase";
        const auto authoringRoot = sandboxRoot / "authoring";
        const auto exportDir = sandboxRoot / "Export";
        if (std::filesystem::is_directory(srcFixture)) {
            RENDER_CHECK(CopyDirectoryRecursiveClean(srcFixture, authoringRoot), "Copied M21 IntegratedShowcase fixture");
        } else {
            RENDER_CHECK(AuthorIntegratedFixture(authoringRoot), "Generated M21 IntegratedShowcase fixture");
        }

        const auto projPath = authoringRoot / "M21_IntegratedShowcase.kiteproj";
        const auto assetsDir = authoringRoot / "assets";
        FileSystem::SetAssetDirectory(assetsDir);
        AssetManager::Init(assetsDir);

        CookSettings cook;
        cook.ProjectPath = projPath;
        cook.AssetDirectory = assetsDir;
        cook.OutputDirectory = exportDir;
        cook.PackageName = "Data.kitepak";
        cook.Profile = CookProfile::Shipping;
        cook.TargetBackends = mode;
        cook.BakeMeshesToBinary = true;
        cook.CookTextures = true;
        cook.StripRawCookedTextures = true;
        cook.IncludeShaders = true;
        cook.PrewarmShaders = true;
        cook.ShaderDirectory = KITE_SHADER_DIR;
        cook.ExecutableDirectory = KITE_RUNTIME_DIR;
        cook.CopyExecutables = true;
        cook.RequireScriptsDll = false;
        cook.RunAssetLintPreflight = true;
        cook.DerivedCacheDirectory = sandboxRoot / "SharedDerivedCache";

        const CookResult cookRes = ProjectCooker::CookProject(cook);
        RENDER_CHECK(cookRes.Success && cookRes.VerifiedPackageIntegrity && cookRes.VerifiedRuntimeContent,
                     ("CookProject [" + mode + "] succeeded: " + cookRes.ErrorMessage).c_str());

        RENDER_CHECK(!std::filesystem::exists(exportDir / "dxcompiler.dll") &&
                     !std::filesystem::exists(exportDir / "dxil.dll") &&
                     !std::filesystem::exists(exportDir / "Resources") &&
                     !std::filesystem::exists(exportDir / "assets"),
                     "Shipping Export directory omits dxcompiler.dll, dxil.dll, Resources/, and loose assets/");

        const std::string rhiArg = (mode == "vulkan") ? "vulkan" : (mode == "opengl" ? "opengl" : "dx12");
        const std::string expectedBackend = (mode == "vulkan") ? "Vulkan" : (mode == "opengl" ? "OpenGL" : "Direct3D 12");
        const std::filesystem::path looseRuntimeExe = std::filesystem::path(KITE_RUNTIME_DIR) / "KiteRuntime.exe";
        const std::filesystem::path pakRuntimeExe = exportDir / "KiteRuntime.exe";
        const std::filesystem::path loosePng = sandboxRoot / "loose_frame.png";
        const std::filesystem::path looseTrace = sandboxRoot / "loose_trace.txt";
        const std::filesystem::path pakPng = exportDir / "pak_frame.png";
        const std::filesystem::path pakTrace = exportDir / "pak_trace.txt";

        FileSystem::UnmountPackage();
        AssetManager::Shutdown();

        // 1. Loose run (against authoringRoot BEFORE deletion)
        {
            uint32_t exitCode = 1;
            std::string log;
            std::string args = "--project=\"" + PathToUtf8(projPath) + "\""
                + " --rhi=" + rhiArg + " --no-fallback --frames=18 --fixed-step-dt=0.016666667"
                + " --ui-verify-sequence"
                + " --capture-frame=\"" + PathToUtf8(loosePng) + "\""
                + " --trace-out=\"" + PathToUtf8(looseTrace) + "\"";
            if (mode != "opengl") args += " --rhi-validation";
            RENDER_CHECK(RunDetachedExecutable(looseRuntimeExe, std::filesystem::path(KITE_TEST_SOURCE_DIR), args, sandboxRoot / "loose.log", 240000u, exitCode, log),
                         "Executed loose KiteRuntime run");
            RENDER_CHECK(exitCode == 0u && log.find("[NRI Error]") == std::string::npos &&
                         log.find("RHI Active Backend: " + expectedBackend) != std::string::npos &&
                         log.find("[RUNTIME_UI_VERIFY] PASS") != std::string::npos,
                         ("Loose run [" + mode + "] exited 0 with zero [NRI Error]:\n" + log).c_str());
        }

        // 2. Delete authoring tree completely before launching detached strict packaged player
        std::error_code ec;
        std::filesystem::remove_all(authoringRoot, ec);
        RENDER_CHECK(!std::filesystem::exists(authoringRoot), "Removed authoring tree before packaged run");

        // 3. Packaged strict run (detached Export directory)
        {
            uint32_t exitCode = 1;
            std::string log;
            std::string args = "--rhi=" + rhiArg + " --no-fallback --frames=18 --fixed-step-dt=0.016666667"
                + " --ui-verify-sequence"
                + " --capture-frame=\"" + PathToUtf8(pakPng) + "\""
                + " --trace-out=\"" + PathToUtf8(pakTrace) + "\"";
            if (mode != "opengl") args += " --rhi-validation --require-prewarmed-shaders";
            RENDER_CHECK(RunDetachedExecutable(pakRuntimeExe, exportDir, args, sandboxRoot / "pak.log", 120000u, exitCode, log),
                         "Executed detached packaged KiteRuntime run");
            RENDER_CHECK(exitCode == 0u && log.find("[NRI Error]") == std::string::npos &&
                         log.find("RHI Active Backend: " + expectedBackend) != std::string::npos &&
                         log.find("[RUNTIME_UI_VERIFY] PASS") != std::string::npos,
                         ("Packaged run [" + mode + "] exited 0 with zero [NRI Error]:\n" + log).c_str());
            if (mode != "opengl") {
                RENDER_CHECK(log.find("Runtime frames presented: 18") != std::string::npos &&
                             log.find("dxc=0 initialized=0") != std::string::npos &&
                             log.find("Runtime shader cache stats: hits=0 ") == std::string::npos,
                             "Native packaged Shipping run used 100% prewarmed .kiteshader cache with zero DXC");
            }
        }

        // 4. Verify ordered fixed-tick trace parity & golden frame pixel parity
        RENDER_CHECK(VerifyParityAndPixels(looseTrace, pakTrace, loosePng, pakPng, mode),
                     "Verified loose vs packaged trace & golden frame parity");

        // 5. Write validated M23 handoff bundle metadata for this backend
        {
            const std::string bundleJson = "{\n"
                "  \"backend\": \"" + mode + "\",\n"
                "  \"packageSHA256\": \"" + SHA256Hasher::ComputeFile(cookRes.PackagePath).ToHex() + "\",\n"
                "  \"receiptSHA256\": \"" + SHA256Hasher::ComputeFile(cookRes.ReceiptPath).ToHex() + "\",\n"
                "  \"traceSHA256\": \"" + SHA256Hasher::ComputeFile(pakTrace).ToHex() + "\",\n"
                "  \"goldenFrameSHA256\": \"" + SHA256Hasher::ComputeFile(pakPng).ToHex() + "\"\n"
                "}\n";
            RENDER_CHECK(FileSystem::WriteTextFileAtomically(sandboxRoot / "M23_HandoffBundle" / ("Handoff_" + mode + ".json"), bundleJson),
                         "Saved backend M23 handoff manifest");
        }
        RENDER_CHECK(VerifyM24PackagedRuntimeParity(mode, sandboxRoot / "SharedDerivedCache"), "Verified M24 probe/decal packaged runtime round-trip");
        return true;
#else
        (void)mode;
        return true;
#endif
    }

} // namespace

int main(int argc, char** argv) {
    Kite::RenderTests::ConfigureFailureReporting();
    Kite::Log::Init();

    if (argc < 2) {
        std::cerr << "Usage: KitePackagedProductTests <cook|dx12|vulkan|opengl|generate-fixture <dir>>\n";
        return 2;
    }

    const std::string mode = ToLowerCopy(argv[1]);
    if (mode == "generate-fixture") {
        const std::filesystem::path dir = (argc >= 3 && argv[2])
            ? std::filesystem::path(argv[2])
            : (std::filesystem::path(KITE_TEST_SOURCE_DIR) / "Tests/Fixtures/M21/IntegratedShowcase");
        AssetStateGuard assetGuard;
        JobGuard jobGuard;
        if (!AuthorIntegratedFixture(dir)) {
            std::cerr << "[PackagedProduct] generate-fixture FAIL\n";
            return 1;
        }
        std::cout << "[PackagedProduct] generate-fixture PASS -> " << PathToUtf8(dir) << "\n";
        return 0;
    }

    bool ok = false;
    if (mode == "cook") {
        ok = VerifyCPUAndHandoff();
    } else if (mode == "dx12" || mode == "vulkan" || mode == "opengl") {
        ok = RunBackendParity(mode);
    } else if (mode == "m24-cook") {
        const auto cacheDir = std::filesystem::temp_directory_path() / "kite_m24_standalone_cache";
        ok = VerifyM24PackagedRoundTripCPU(cacheDir);
    } else if (mode == "m24-dx12" || mode == "m24-vulkan" || mode == "m24-opengl") {
        const auto backend = mode.substr(4);
        const auto cacheDir = std::filesystem::temp_directory_path() / ("kite_m24_standalone_cache_" + mode);
        ok = VerifyM24PackagedRuntimeParity(backend, cacheDir) &&
             VerifyM24LayeredDecalsRuntimeParity(backend, cacheDir);
    } else {
        std::cerr << "Unknown mode: " << mode << "\n";
        return 2;
    }

    std::cout << "PackagedProduct[" << mode << "] " << (ok ? "PASS" : "FAIL") << "\n";
    return ok ? 0 : 1;
}
