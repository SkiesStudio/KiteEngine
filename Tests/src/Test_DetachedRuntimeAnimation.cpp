#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/ProjectCooker.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/Components.hpp>
#include <Axle/LightingComponents.hpp>
#include <Axle/CameraComponents.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/ImageSource.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/Material.hpp>
#include <Axle/Package.hpp>
#include <Axle/Path.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/Project.hpp>
#include <Axle/ProjectSerializer.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneExtraction.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/SkeletalMesh.hpp>
#include <Axle/Skeleton.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace Axle;

namespace {

#define DETACH_CHECK(cond, msg)                                                                                       \
    do {                                                                                                              \
        if (!(cond)) {                                                                                                \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";                           \
            return false;                                                                                             \
        }                                                                                                             \
    } while (0)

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
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    bool WriteStubFile(const std::filesystem::path& p, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        return out.good();
    }

    std::string ToLowerCopy(std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    bool SaveSolidEmissiveMaterial(const std::filesystem::path& path, const std::string& name, const glm::vec3& rgb) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        Material mat(name);
        mat.SetSurfaceType(SurfaceType::Opaque);
        mat.SetCullMode(CullMode::None);
        mat.SetAlbedoColor(glm::vec4(rgb, 1.0f));
        mat.SetEmissionColor(rgb);
        mat.SetEmissionIntensity(1.0f);
        mat.SetRoughness(0.95f);
        mat.SetMetallic(0.0f);
        return mat.Save(path);
    }

    struct AuthoredFixtureInfo {
        SkeletonDefinition RigDef;
        SkeletalMeshDefinition MeshDef;
        AnimationClipDefinition ClipUpDef;
        AnimationClipDefinition ClipDownDef;
        AnimatorControllerDefinition CtrlDef;
        AnimationRetargetProfileDefinition RetargetDef;
        std::filesystem::path ProjectPath;
        std::filesystem::path AssetsDir;
    };

    bool AuthorTwoActorAnimationProject(const std::filesystem::path& authoringRoot, AuthoredFixtureInfo& outInfo) {
        const auto assets = authoringRoot / "assets";
        outInfo.AssetsDir = assets;
        outInfo.ProjectPath = authoringRoot / "Project.axleproj";

        std::error_code ec;
        std::filesystem::create_directories(assets / "anim", ec);
        std::filesystem::create_directories(assets / "materials", ec);
        std::filesystem::create_directories(assets / "scenes", ec);
        std::filesystem::create_directories(assets / "raw", ec);
        std::filesystem::create_directories(assets / "retarget", ec);

        FileSystem::SetAssetDirectory(assets);
        AssetManager::Init(assets);

        // 1. Project file
        {
            auto proj = Project::New(authoringRoot);
            DETACH_CHECK(bool(proj), "Created authoring Project instance");
            auto& cfg = proj->GetConfig();
            cfg.Name = "M19A41DetachedSmoke";
            cfg.AssetDirectory = "assets";
            cfg.StartScene = "scenes/TwoActorSmoke.axlescene";
            cfg.RHIBackend = "Direct3D12";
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
            ProjectSerializer projSer(proj);
            DETACH_CHECK(projSer.Serialize(outInfo.ProjectPath), "Serialized authoring Project.axleproj");
        }

        // 2. Shared PBR materials (2 defaults + 2 per-SlotId overrides)
        DETACH_CHECK(SaveSolidEmissiveMaterial(assets / "materials/M_Red.axleasset", "M_Red", { 1.0f, 0.0f, 0.0f }) &&
                     SaveSolidEmissiveMaterial(assets / "materials/M_Green.axleasset", "M_Green", { 0.0f, 1.0f, 0.0f }) &&
                     SaveSolidEmissiveMaterial(assets / "materials/M_Blue.axleasset", "M_Blue", { 0.0f, 0.0f, 1.0f }) &&
                     SaveSolidEmissiveMaterial(assets / "materials/M_Yellow.axleasset", "M_Yellow", { 1.0f, 1.0f, 0.0f }),
                     "Saved all 4 .axleasset PBR materials");

        // 3. Shared 3-bone topological skeleton
        {
            auto& rig = outInfo.RigDef;
            rig.Id = "rig-detached-smoke";
            rig.Name = "SharedSmokeRig";

            Bone b0;
            b0.ID = 0;
            b0.Name = "Root";
            b0.ParentID = -1;
            b0.HasExplicitBindTRS = true;
            b0.LocalTransform = glm::mat4(1.0f);

            Bone b1;
            b1.ID = 1;
            b1.Name = "Sub0Bone";
            b1.ParentID = 0;
            b1.HasExplicitBindTRS = true;
            b1.LocalTransform = glm::mat4(1.0f);

            Bone b2;
            b2.ID = 2;
            b2.Name = "Sub1Bone";
            b2.ParentID = 0;
            b2.HasExplicitBindTRS = true;
            b2.LocalTransform = glm::mat4(1.0f);

            rig.Bones = { b0, b1, b2 };
            Skeleton runtimeRig("SharedSmokeRig");
            for (const auto& b : rig.Bones) runtimeRig.AddBone(b);
            DETACH_CHECK(runtimeRig.ComputeInverseBindMatrices(), "Computed inverse bind matrices");
            rig.Bones = runtimeRig.GetBones();
            rig.CompatibilitySignature = SkeletonDefinition::ComputeSignature(rig.Bones);

            std::string err;
            DETACH_CHECK(AnimationAssetCodec::SaveSkeleton((assets / "anim/SharedRig.axleasset").generic_string(), rig, &err),
                         ("Saved SharedRig.axleasset: " + err).c_str());
        }

        // 4. Shared 2-submesh 96-byte .skelgeom v3 + SkeletalMesh .axleasset
        {
            SkeletalMeshData geo;
            geo.Name = "SharedCharacterGeo";
            geo.MaterialSlots = {
                { "slot_body", "Body", "materials/M_Red.axleasset" },
                { "slot_accent", "Accent", "materials/M_Green.axleasset" }
            };

            auto appendQuad = [&](float minX, float maxX, uint32_t jointIdx, uint32_t slotIdx) {
                const uint32_t baseVert = static_cast<uint32_t>(geo.Vertices.size());
                const uint32_t firstIdx = static_cast<uint32_t>(geo.Indices.size());
                const glm::vec3 corners[4] = {
                    { minX, -0.50f, 0.0f },
                    { maxX, -0.50f, 0.0f },
                    { maxX,  0.50f, 0.0f },
                    { minX,  0.50f, 0.0f }
                };
                const glm::vec2 uvs[4] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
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
                geo.Indices.insert(geo.Indices.end(), {
                    baseVert + 0u, baseVert + 1u, baseVert + 2u,
                    baseVert + 0u, baseVert + 2u, baseVert + 3u
                });
                geo.Submeshes.push_back({ firstIdx, 6u, slotIdx });
            };

            appendQuad(-0.55f, -0.05f, 1u, 0u); // slot_body -> x offset [-0.55, -0.05], center x=-0.30
            appendQuad(+0.05f, +0.55f, 2u, 1u); // slot_accent -> x offset [+0.05, +0.55], center x=+0.30
            geo.ComputeTangents();
            geo.ComputeJointInfluenceBounds();

            std::string err;
            DETACH_CHECK(AnimationAssetCodec::BakeSkeletalMeshGeometry(
                             (assets / "anim/SharedCharacter.skelgeom").generic_string(),
                             geo, outInfo.RigDef.CompatibilitySignature, &err),
                         ("Baked .skelgeom v3: " + err).c_str());

            auto& mesh = outInfo.MeshDef;
            mesh.Id = "mesh-detached-smoke";
            mesh.Name = "SharedCharacter";
            mesh.SkeletonRef = "anim/SharedRig.axleasset";
            mesh.GeometryRef = "anim/SharedCharacter.skelgeom";
            mesh.SourceImportPath = "raw/character.fbx"; // EditorOnly provenance; raw FBX omitted from .axlepak!
            mesh.MaterialSlots = geo.MaterialSlots;
            DETACH_CHECK(AnimationAssetCodec::SaveSkeletalMesh((assets / "anim/SharedCharacter.axleasset").generic_string(), mesh, &err),
                         ("Saved SharedCharacter.axleasset: " + err).c_str());
        }

        // 5. Two AnimationClips holding initial pose through t=0.26s (safe past frame-1 0.25s cap) and sliding by t=0.31s
        auto buildSlideClip = [&](const std::string& id, const std::string& name, float startY, float endY,
                                  const std::filesystem::path& path, AnimationClipDefinition& outClip) -> bool {
            outClip.Id = id;
            outClip.Name = name;
            outClip.SkeletonRef = "anim/SharedRig.axleasset";
            outClip.CompatibilitySignature = outInfo.RigDef.CompatibilitySignature;
            outClip.Duration = 0.40f;
            outClip.FrameRate = 30.0f;

            for (const char* boneName : { "Sub0Bone", "Sub1Bone" }) {
                AnimationChannel ch;
                ch.BoneName = boneName;
                ch.Positions = {
                    { 0.00f, glm::vec3(0.0f, startY, 0.0f) },
                    { 0.26f, glm::vec3(0.0f, startY, 0.0f) },
                    { 0.31f, glm::vec3(0.0f, endY, 0.0f) },
                    { 0.40f, glm::vec3(0.0f, endY, 0.0f) }
                };
                outClip.Channels.push_back(std::move(ch));
            }
            AnimationFloatCurve curve;
            curve.Id = "c-lift";
            curve.Name = "LiftProgress";
            curve.Interpolation = AnimationInterpolation::Linear;
            curve.Keys = { { 0.00f, 0.0f }, { 0.40f, 1.0f } };
            outClip.Curves.push_back(std::move(curve));

            std::string err;
            DETACH_CHECK(AnimationAssetCodec::SaveAnimationClip(path.generic_string(), outClip, &err),
                         ("Saved AnimationClip " + name + ": " + err).c_str());
            return true;
        };

        if (!buildSlideClip("clip-up", "SlideUp", -1.4f, +1.4f, assets / "anim/Clip_SlideUp.axleasset", outInfo.ClipUpDef)) return false;
        if (!buildSlideClip("clip-down", "SlideDown", +1.4f, -1.4f, assets / "anim/Clip_SlideDown.axleasset", outInfo.ClipDownDef)) return false;

        // 6. Shared AnimatorController with Bool "InvertMotion" routing two actors to opposite states
        {
            auto& ctrl = outInfo.CtrlDef;
            ctrl.Id = "ctrl-detached-smoke";
            ctrl.Name = "SharedController";
            ctrl.SkeletonRef = "anim/SharedRig.axleasset";
            ctrl.CompatibilitySignature = outInfo.RigDef.CompatibilitySignature;
            ctrl.EntryStateId = "s-up";

            ParameterDefinition pInv;
            pInv.Id = "p-invert";
            pInv.Name = "InvertMotion";
            pInv.Type = AnimatorParameterType::Bool;
            pInv.Default = false;
            ctrl.Parameters = { pInv };

            StateDefinition sUp;
            sUp.Id = "s-up";
            sUp.Name = "Up";
            sUp.NodeType = AnimationNodeType::Clip;
            sUp.MotionAssetRef = "anim/Clip_SlideUp.axleasset";
            sUp.Loop = false;

            StateDefinition sDown;
            sDown.Id = "s-down";
            sDown.Name = "Down";
            sDown.NodeType = AnimationNodeType::Clip;
            sDown.MotionAssetRef = "anim/Clip_SlideDown.axleasset";
            sDown.Loop = false;

            ctrl.States = { sUp, sDown };

            TransitionDefinition tr;
            tr.Id = "tr-up-to-down";
            tr.FromState = "s-up";
            tr.ToState = "s-down";
            tr.CrossfadeSeconds = 0.0f;
            tr.BlendMode = TransitionBlendMode::Crossfade;
            tr.HasExitTime = false;
            tr.ConditionGroups = { { { { "p-invert", ConditionOperator::IsTrue, true } } } };
            ctrl.Transitions = { tr };

            std::string err;
            DETACH_CHECK(AnimationAssetCodec::SaveAnimatorController((assets / "anim/SharedController.axleasset").generic_string(), ctrl, &err),
                         ("Saved SharedController.axleasset: " + err).c_str());
        }

        // 7. Forbidden authoring artifacts that MUST NEVER enter Data.axlepak
        DETACH_CHECK(WriteStubFile(assets / "raw/character.fbx", "; Kaydara FBX dummy\n") &&
                     WriteStubFile(assets / "raw/motion.gltf", "{\"asset\":{\"version\":\"2.0\"}}\n") &&
                     WriteStubFile(assets / "raw/motion.glb", "glTFstub") &&
                     WriteStubFile(assets / "raw/motion.bin", "BINstub"),
                     "Wrote forbidden raw DCC stubs in authoring assets/");
        {
            auto& retarget = outInfo.RetargetDef;
            retarget.Id = "prof-excluded";
            retarget.Name = "HeroToGolem";
            retarget.SourceSkeletonRef = "anim/SharedRig.axleasset";
            retarget.SourceRigSignature = outInfo.RigDef.CompatibilitySignature;
            retarget.TargetSkeletonRef = "anim/SharedRig.axleasset";
            retarget.TargetRigSignature = outInfo.RigDef.CompatibilitySignature;
            retarget.SourceRootBoneName = "Root";
            retarget.TargetRootBoneName = "Root";
            retarget.JointMappings = {
                { "m0", "Root", "j-root", "Root", "j-root", RetargetChainRole::Root, true },
                { "m1", "Sub0Bone", "j-sub0", "Sub0Bone", "j-sub0", RetargetChainRole::Spine, true },
                { "m2", "Sub1Bone", "j-sub1", "Sub1Bone", "j-sub1", RetargetChainRole::Head, true }
            };
            std::string err;
            DETACH_CHECK(AnimationAssetCodec::SaveRetargetProfile((assets / "retarget/HeroToGolem.axleasset").generic_string(), retarget, &err),
                         ("Saved EditorOnly AnimationRetargetProfile: " + err).c_str());
        }

        AssetManager::Sync();

        // 8. Authored scene TwoActorSmoke.axlescene (two actors sharing mesh, rig, and controller)
        {
            Scene scene;
            Entity sky = scene.CreateEntity("DisabledSky");
            sky.AddComponent<SkyboxComponent>().Enabled = false;

            Entity cam = scene.CreateEntity("MainCamera");
            cam.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 7.5f);
            auto& cc = cam.AddComponent<CameraComponent>();
            cc.Primary = true;
            cc.FOV = 55.0f;
            cc.NearClip = 0.1f;
            cc.FarClip = 100.0f;

            Entity heroLeft = scene.CreateEntity("HeroLeft");
            heroLeft.GetComponent<TransformComponent>().Translation = glm::vec3(-2.0f, 0.0f, 0.0f);
            auto& smcL = heroLeft.AddComponent<SkeletalMeshComponent>();
            smcL.AssetPath = "anim/SharedCharacter.axleasset";
            smcL.CastShadows = false;
            smcL.Visible = true;
            auto& acL = heroLeft.AddComponent<AnimatorComponent>();
            acL.ControllerPath = "anim/SharedController.axleasset";
            acL.Playing = true;
            acL.BoolOverrides["InvertMotion"] = false;

            Entity heroRight = scene.CreateEntity("HeroRight");
            heroRight.GetComponent<TransformComponent>().Translation = glm::vec3(+2.0f, 0.0f, 0.0f);
            auto& smcR = heroRight.AddComponent<SkeletalMeshComponent>();
            smcR.AssetPath = "anim/SharedCharacter.axleasset";
            smcR.MaterialOverrides["slot_body"] = "materials/M_Blue.axleasset";
            smcR.MaterialOverrides["slot_accent"] = "materials/M_Yellow.axleasset";
            smcR.CastShadows = false;
            smcR.Visible = true;
            auto& acR = heroRight.AddComponent<AnimatorComponent>();
            acR.ControllerPath = "anim/SharedController.axleasset";
            acR.Playing = true;
            acR.BoolOverrides["InvertMotion"] = true;

            DETACH_CHECK(SceneSerializer(&scene).Serialize(assets / "scenes/TwoActorSmoke.axlescene"),
                         "Serialized TwoActorSmoke.axlescene");
        }

        return true;
    }

    bool VerifyPackagedEntriesAndExclusions(const std::filesystem::path& pakPath, bool expectSkelGeomPresent) {
        Package pkg;
        DETACH_CHECK(pkg.Open(pakPath), "Opened cooked Data.axlepak");
        const char* requiredAssets[] = {
            "Project.axleproj",
            "scenes/TwoActorSmoke.axlescene",
            "anim/SharedRig.axleasset",
            "anim/SharedCharacter.axleasset",
            "anim/Clip_SlideUp.axleasset",
            "anim/Clip_SlideDown.axleasset",
            "anim/SharedController.axleasset",
            "materials/M_Red.axleasset",
            "materials/M_Green.axleasset",
            "materials/M_Blue.axleasset",
            "materials/M_Yellow.axleasset"
        };
        for (const char* entry : requiredAssets) {
            DETACH_CHECK(pkg.HasEntry(entry), (std::string("Data.axlepak contains required entry: ") + entry).c_str());
        }
        DETACH_CHECK(pkg.HasEntry("anim/SharedCharacter.skelgeom") == expectSkelGeomPresent,
                     expectSkelGeomPresent ? "Data.axlepak contains anim/SharedCharacter.skelgeom"
                                           : "Negative package omits anim/SharedCharacter.skelgeom");

        const char* forbiddenAssets[] = {
            "raw/character.fbx",
            "raw/motion.gltf",
            "raw/motion.glb",
            "raw/motion.bin",
            "retarget/HeroToGolem.axleasset"
        };
        for (const char* forbidden : forbiddenAssets) {
            DETACH_CHECK(!pkg.HasEntry(forbidden), (std::string("Data.axlepak excludes forbidden entry: ") + forbidden).c_str());
        }
        return true;
    }

    bool RunMissingRequiredRuntimeAssetNegativeCheck(const std::filesystem::path& authoringAssetsDir,
                                                     const std::filesystem::path& workRoot) {
        const auto brokenAssets = workRoot / "broken_assets";
        const auto brokenExport = workRoot / "broken_export";
        std::error_code ec;
        std::filesystem::create_directories(brokenAssets, ec);
        if (!ec) {
            std::filesystem::copy(authoringAssetsDir, brokenAssets, std::filesystem::copy_options::recursive, ec);
        }
        DETACH_CHECK(!ec, ("Copied authoring assets for negative missing-skelgeom check: " + ec.message()).c_str());
        DETACH_CHECK(std::filesystem::remove(brokenAssets / "anim/SharedCharacter.skelgeom", ec),
                     "Deleted SharedCharacter.skelgeom prior to negative cook");

        CookSettings settings;
        settings.ProjectPath = authoringAssetsDir.parent_path() / "Project.axleproj";
        settings.AssetDirectory = brokenAssets;
        settings.OutputDirectory = brokenExport;
        settings.PackageName = "Data.axlepak";
        settings.BakeMeshesToBinary = false;
        settings.IncludeShaders = false;
        settings.CopyExecutables = false;
        const CookResult res = ProjectCooker::CookProject(settings);
        DETACH_CHECK(res.Success, "Negative fixture cooked without .skelgeom");
        DETACH_CHECK(VerifyPackagedEntriesAndExclusions(res.PackagePath, false),
                     "Negative .axlepak confirmed missing .skelgeom and raw exclusions");

        // Remove all disk sources before mounting negative package
        std::filesystem::remove_all(brokenAssets, ec);
        FileSystem::UnmountPackage();
        AssetManager::Shutdown();
        DETACH_CHECK(FileSystem::MountPackage(res.PackagePath), "Mounted negative Data.axlepak");
        const auto virtualRoot = brokenExport / "assets";
        FileSystem::SetAssetDirectory(virtualRoot);
        AssetManager::Init(virtualRoot);

        Scene brokenScene;
        SceneSerializer ser(&brokenScene);
        DETACH_CHECK(ser.Deserialize(virtualRoot / "scenes/TwoActorSmoke.axlescene"),
                     "Deserialized scene schema with missing .skelgeom");
        auto view = brokenScene.GetRegistry().view<SkeletalMeshComponent>();
        DETACH_CHECK(view.size() == 2u, "Found two skeletal mesh entities for missing-asset check");
        for (auto e : view) {
            const auto& smc = view.get<SkeletalMeshComponent>(e);
            DETACH_CHECK(smc.Mesh == nullptr && !smc.BindingDiagnostic.empty(),
                         "Missing .skelgeom produces null Mesh and explicit BindingDiagnostic (no hidden inline fallback)");
        }
        const RenderWorld rw = ExtractRenderWorld(brokenScene);
        DETACH_CHECK(rw.Skins.empty(), "Missing .skelgeom produces zero RenderSkinInstance draws");
        FileSystem::UnmountPackage();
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
        DETACH_CHECK(hLog != INVALID_HANDLE_VALUE, "Created child log file handle");

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = hLog;
        si.hStdError = hLog;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

        PROCESS_INFORMATION pi{};
        std::wstring cmdLine = L"\"" + exePath.wstring() + L"\"";
        if (!args.empty()) {
            const std::wstring wArgs = PathFromUtf8(args).wstring();
            cmdLine += L" " + wArgs;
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

        const DWORD waitRes = WaitForSingleObject(pi.hProcess, timeoutMs);
        if (waitRes == WAIT_TIMEOUT) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 5000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            CloseHandle(hLog);
            std::cerr << "Detached AxleRuntime timed out after " << timeoutMs << "ms\n";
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
#endif

    bool ProjectWorldPoint(const PerspectiveCamera& cam, uint32_t width, uint32_t height,
                           const glm::vec3& wp, uint32_t& outX, uint32_t& outY) {
        const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(wp, 1.0f);
        if (clip.w <= 1e-5f) return false;
        const float u = (clip.x / clip.w) * 0.5f + 0.5f;
        const float v = 0.5f - (clip.y / clip.w) * 0.5f;
        if (u < 0.0f || u >= 1.0f || v < 0.0f || v >= 1.0f) return false;
        outX = std::min(width - 1u, static_cast<uint32_t>(u * static_cast<float>(width)));
        outY = std::min(height - 1u, static_cast<uint32_t>(v * static_cast<float>(height)));
        return true;
    }

    glm::ivec3 SampleAverage3x3(const ImageMipData& mip, uint32_t cx, uint32_t cy) {
        int sumR = 0, sumG = 0, sumB = 0, count = 0;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const int px = std::clamp<int>(static_cast<int>(cx) + dx, 0, static_cast<int>(mip.Width) - 1);
                const int py = std::clamp<int>(static_cast<int>(cy) + dy, 0, static_cast<int>(mip.Height) - 1);
                const size_t idx = (static_cast<size_t>(py) * mip.Width + static_cast<size_t>(px)) * 4u;
                sumR += mip.Pixels[idx + 0u];
                sumG += mip.Pixels[idx + 1u];
                sumB += mip.Pixels[idx + 2u];
                ++count;
            }
        }
        return glm::ivec3(sumR / count, sumG / count, sumB / count);
    }

    bool VerifyDetachedCapturePng(const std::filesystem::path& pngPath, bool isLateFrame, const std::string& label) {
        const ImageSourceData decoded = LoadImageSource(pngPath);
        DETACH_CHECK(decoded.Error.empty() && decoded.Image && !decoded.Image->Mips.empty() && !decoded.Image->HDR,
                     ("Decoded detached PNG " + label + ": " + decoded.Error).c_str());
        const auto& mip = decoded.Image->Mips[0];
        DETACH_CHECK(mip.Width > 0 && mip.Height > 0 && mip.Pixels.size() == size_t(mip.Width) * mip.Height * 4u,
                     "Detached PNG has valid RGBA8 dimensions");

        const float aspect = static_cast<float>(mip.Width) / static_cast<float>(mip.Height);
        PerspectiveCamera cam(55.0f, aspect, 0.1f, 100.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 7.5f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 0.0f, 7.5f));

        auto sampleAtWorld = [&](const glm::vec3& wp, glm::ivec3& outRgb) -> bool {
            uint32_t px = 0, py = 0;
            if (!ProjectWorldPoint(cam, mip.Width, mip.Height, wp, px, py)) return false;
            outRgb = SampleAverage3x3(mip, px, py);
            return true;
        };

        const float yLeftActive = isLateFrame ? +1.4f : -1.4f;
        const float yLeftEmpty = isLateFrame ? -1.4f : +1.4f;
        const float yRightActive = isLateFrame ? -1.4f : +1.4f;
        const float yRightEmpty = isLateFrame ? +1.4f : -1.4f;

        glm::ivec3 leftRed{}, leftGreen{}, leftVacatedRed{}, leftVacatedGreen{};
        glm::ivec3 rightBlue{}, rightYellow{}, rightVacatedBlue{}, rightVacatedYellow{};
        DETACH_CHECK(sampleAtWorld({ -2.30f, yLeftActive, 0.0f }, leftRed) &&
                     sampleAtWorld({ -1.70f, yLeftActive, 0.0f }, leftGreen) &&
                     sampleAtWorld({ -2.30f, yLeftEmpty, 0.0f }, leftVacatedRed) &&
                     sampleAtWorld({ -1.70f, yLeftEmpty, 0.0f }, leftVacatedGreen) &&
                     sampleAtWorld({ +1.70f, yRightActive, 0.0f }, rightBlue) &&
                     sampleAtWorld({ +2.30f, yRightActive, 0.0f }, rightYellow) &&
                     sampleAtWorld({ +1.70f, yRightEmpty, 0.0f }, rightVacatedBlue) &&
                     sampleAtWorld({ +2.30f, yRightEmpty, 0.0f }, rightVacatedYellow),
                     "Projected all detached Runtime smoke probe coordinates into PNG");

        std::cout << "  [Detached " << label << " " << mip.Width << "x" << mip.Height << "] "
                  << "L_red=(" << leftRed.r << "," << leftRed.g << "," << leftRed.b << ") "
                  << "L_green=(" << leftGreen.r << "," << leftGreen.g << "," << leftGreen.b << ") "
                  << "R_blue=(" << rightBlue.r << "," << rightBlue.g << "," << rightBlue.b << ") "
                  << "R_yellow=(" << rightYellow.r << "," << rightYellow.g << "," << rightYellow.b << ")\n";

        DETACH_CHECK(leftRed.r > 180 && leftRed.r > leftRed.g + 120 && leftRed.r > leftRed.b + 120,
                     ("Detached " + label + " HeroLeft slot_body rendered bright red at expected pose").c_str());
        DETACH_CHECK(leftGreen.g > 180 && leftGreen.g > leftGreen.r + 120 && leftGreen.g > leftGreen.b + 120,
                     ("Detached " + label + " HeroLeft slot_accent rendered bright green at expected pose").c_str());
        DETACH_CHECK(rightBlue.b > 180 && rightBlue.b > rightBlue.r + 120 && rightBlue.b > rightBlue.g + 120,
                     ("Detached " + label + " HeroRight slot_body override rendered bright blue at expected pose").c_str());
        DETACH_CHECK(rightYellow.r > 180 && rightYellow.g > 180 && rightYellow.b < 60,
                     ("Detached " + label + " HeroRight slot_accent override rendered bright yellow at expected pose").c_str());

        auto isDark = [](const glm::ivec3& rgb) { return rgb.r < 40 && rgb.g < 40 && rgb.b < 40; };
        DETACH_CHECK(isDark(leftVacatedRed) && isDark(leftVacatedGreen) &&
                     isDark(rightVacatedBlue) && isDark(rightVacatedYellow),
                     ("Detached " + label + " confirmed inactive/vacated pose positions remain unlit background").c_str());
        return true;
    }

    bool VerifyNoGPUValidationErrors(const std::string& logText, const std::string& expectedBackendName, const std::string& label) {
        DETACH_CHECK(logText.find("RHI Active Backend: " + expectedBackendName) != std::string::npos,
                     ("Detached " + label + " ran strictly on " + expectedBackendName).c_str());
        DETACH_CHECK(logText.find("Runtime render context: Native sampled presentation") != std::string::npos,
                     ("Detached " + label + " used native sampled presentation (no OpenGL fallback)").c_str());
        const std::string lower = ToLowerCopy(logText);
        DETACH_CHECK(logText.find("[NRI Error]") == std::string::npos &&
                     logText.find("D3D12 ERROR") == std::string::npos &&
                     logText.find("VUID-") == std::string::npos &&
                     lower.find("validation error") == std::string::npos &&
                     lower.find("falling back to opengl") == std::string::npos,
                     ("Detached " + label + " produced zero NRI/D3D12/Vulkan validation errors or fallbacks").c_str());
        return true;
    }

    bool RunMode(const std::string& mode) {
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto tempBase = std::filesystem::temp_directory_path();
        const auto authoringRoot = tempBase / ("axle_m19_a41_author_" + mode + "_" + stamp);
        const auto detachedDir = tempBase / ("axle_m19_a41_detached_" + mode + "_" + stamp);

        // Ensure detached test directory sits strictly outside source checkout
        {
            const auto repoCanon = std::filesystem::weakly_canonical(AXLE_TEST_SOURCE_DIR);
            const auto detachedCanon = std::filesystem::weakly_canonical(tempBase);
            const auto rel = detachedCanon.lexically_relative(repoCanon);
            DETACH_CHECK(rel.empty() || rel.is_absolute() || *rel.begin() == "..",
                         "Detached test root resolves outside AxleEngine checkout");
        }

        TempDirCleanup cleanAuthor{ authoringRoot, false };
        TempDirCleanup cleanDetached{ detachedDir, true };
        AssetStateGuard assetGuard;
        JobGuard jobGuard;

        AuthoredFixtureInfo authored;
        DETACH_CHECK(AuthorTwoActorAnimationProject(authoringRoot, authored),
                     "Authored clean-slate two-actor M19-A4.1 fixture project");

        CookSettings cookSettings;
        cookSettings.ProjectPath = authored.ProjectPath;
        cookSettings.AssetDirectory = authored.AssetsDir;
        cookSettings.OutputDirectory = detachedDir;
        cookSettings.PackageName = "Data.axlepak";
        cookSettings.BakeMeshesToBinary = false;
        cookSettings.IncludeShaders = false;
        cookSettings.ExecutableDirectory = AXLE_DETACHED_RUNTIME_DIR;
        cookSettings.CopyExecutables = true;
        cookSettings.RequireScriptsDll = true;
        const CookResult cookRes = ProjectCooker::CookProject(cookSettings);
        DETACH_CHECK(cookRes.Success && cookRes.RuntimeCopied && cookRes.ScriptsCopied,
                     ("AssetCooker produced detached package & executables: " + cookRes.ErrorMessage).c_str());

        DETACH_CHECK(std::filesystem::exists(detachedDir / "AxleRuntime.exe") &&
                     std::filesystem::exists(detachedDir / "AxleScripts.dll") &&
                     std::filesystem::exists(detachedDir / "AxleRuntimeHost.dll") &&
                     std::filesystem::exists(detachedDir / "dxcompiler.dll") &&
                     std::filesystem::exists(detachedDir / "dxil.dll") &&
                     std::filesystem::is_directory(detachedDir / "Resources/Shaders") &&
                     std::filesystem::exists(detachedDir / "Data.axlepak"),
                     "Detached export staged AxleRuntime.exe, DLLs, DXC, Resources/Shaders, and Data.axlepak");
        DETACH_CHECK(!std::filesystem::exists(detachedDir / "Project.axleproj") &&
                     !std::filesystem::exists(detachedDir / "assets"),
                     "Detached export contains zero loose Project.axleproj or assets/");

        DETACH_CHECK(VerifyPackagedEntriesAndExclusions(cookRes.PackagePath, true),
                     "Verified Data.axlepak runtime closure and excluded raw DCC / RetargetProfile");

        if (mode == "cook") {
            const auto negRoot = tempBase / ("axle_m19_a41_neg_" + stamp);
            TempDirCleanup cleanNeg{ negRoot, false };
            DETACH_CHECK(RunMissingRequiredRuntimeAssetNegativeCheck(authored.AssetsDir, negRoot),
                         "Verified missing required .skelgeom fails explicitly without hidden inline fallback");
            std::filesystem::remove_all(authoringRoot);
            DETACH_CHECK(!std::filesystem::exists(authoringRoot), "Deleted authoring directory prior to cleanup");
            cleanDetached.KeepOnExit = false;
            return true;
        }

        // Delete authoring tree completely BEFORE launching detached AxleRuntime.exe
        std::error_code ec;
        std::filesystem::remove_all(authoringRoot, ec);
        DETACH_CHECK(!std::filesystem::exists(authoringRoot), "Removed entire authoring tree before launching AxleRuntime");

        // Also unmount any in-process package before child runs
        FileSystem::UnmountPackage();
        AssetManager::Shutdown();

#ifdef _WIN32
        const std::string backendFlag = (mode == "vulkan") ? "vulkan" : "d3d12";
        const std::string expectedBackend = (mode == "vulkan") ? "Vulkan" : "Direct3D 12";
        const auto runtimeExe = detachedDir / "AxleRuntime.exe";

        // 1. Strict content preflight check outside checkout
        {
            uint32_t exitCode = 1;
            std::string log;
            DETACH_CHECK(RunDetachedExecutable(runtimeExe, detachedDir, "--check-content", detachedDir / "preflight.log", 60000u, exitCode, log),
                         "Executed detached AxleRuntime --check-content");
            DETACH_CHECK(exitCode == 0u && log.find("Compiled Runtime content preflight passed") != std::string::npos,
                         ("Detached --check-content exited 0 and passed (code=" + std::to_string(exitCode) + ")").c_str());
        }

        // 2. Early pose frame (--frames=1) on strict backend + GPU validation
        {
            uint32_t exitCode = 1;
            std::string log;
            const std::string args = "--backend=" + backendFlag + " --no-fallback --rhi-validation --frames=1 --capture-frame=frame_early.png";
            DETACH_CHECK(RunDetachedExecutable(runtimeExe, detachedDir, args, detachedDir / "early.log", 90000u, exitCode, log),
                         "Executed detached AxleRuntime early capture");
            DETACH_CHECK(exitCode == 0u &&
                         log.find("Runtime frames presented: 1") != std::string::npos &&
                         log.find("RUNTIME_FRAME_CAPTURED") != std::string::npos &&
                         log.find("ok=true") != std::string::npos,
                         ("Detached early run exited cleanly and captured frame_early.png (code=" + std::to_string(exitCode) + ")").c_str());
            DETACH_CHECK(VerifyNoGPUValidationErrors(log, expectedBackend, mode + " early"),
                         "Detached early run passed strict backend and zero-validation-error checks");
            DETACH_CHECK(VerifyDetachedCapturePng(detachedDir / "frame_early.png", false, mode + " early"),
                         "Verified early animated two-actor & per-SlotId pixel output in frame_early.png");
        }

        // 3. Late animated pose frame (--frames=90) on strict backend + GPU validation
        {
            uint32_t exitCode = 1;
            std::string log;
            const std::string args = "--backend=" + backendFlag + " --no-fallback --rhi-validation --frames=90 --capture-frame=frame_late.png";
            DETACH_CHECK(RunDetachedExecutable(runtimeExe, detachedDir, args, detachedDir / "late.log", 90000u, exitCode, log),
                         "Executed detached AxleRuntime late animated capture");
            DETACH_CHECK(exitCode == 0u &&
                         log.find("Runtime frames presented: 90") != std::string::npos &&
                         log.find("RUNTIME_FRAME_CAPTURED") != std::string::npos &&
                         log.find("ok=true") != std::string::npos,
                         ("Detached late run exited cleanly and captured frame_late.png (code=" + std::to_string(exitCode) + ")").c_str());
            DETACH_CHECK(VerifyNoGPUValidationErrors(log, expectedBackend, mode + " late"),
                         "Detached late run passed strict backend and zero-validation-error checks");
            DETACH_CHECK(VerifyDetachedCapturePng(detachedDir / "frame_late.png", true, mode + " late"),
                         "Verified late animated two-actor & per-SlotId pixel movement in frame_late.png");
        }
#else
        std::cerr << "Detached Runtime process launch is only implemented on Win32.\n";
        return false;
#endif

        cleanDetached.KeepOnExit = false;
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Log::Init();
    std::string mode = (argc > 1 && argv[1]) ? ToLowerCopy(argv[1]) : "cook";
    if (mode != "cook" && mode != "dx12" && mode != "vulkan") {
        std::cerr << "Usage: AxleDetachedRuntimeAnimationTests [cook|dx12|vulkan]\n";
        return 1;
    }
    if (!RunMode(mode)) {
        std::cerr << "[DetachedRuntimeAnim] " << mode << " FAIL\n";
        return 1;
    }
    std::cout << "[DetachedRuntimeAnim] " << mode << " PASS\n";
    return 0;
}
