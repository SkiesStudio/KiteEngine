#include "TestWorkspace.hpp"
#include "DocumentGuard.hpp"
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/AnimationSceneBinding.hpp>
#include <Axle/AnimationStudioPanel.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/AssetManager.hpp>
#include <Axle/Components.hpp>
#include <Axle/Entity.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/Path.hpp>
#include <Axle/RHIMeshRegistry.hpp>
#include <Axle/RenderService.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SkeletalMeshImporter.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIDiagnostics.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHIShader.hpp>
#include <imgui.h>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#define B11_CHECK(expr) \
    do { \
        if (!(expr)) { \
            std::cerr << "[AnimStudioB11 FAIL " << __LINE__ << "] " #expr "\n"; \
            return false; \
        } \
    } while (0)

namespace {

    using namespace Axle;
    using namespace Axle::RHI;

    struct ScratchAssetEnv {
        std::filesystem::path OldAssetRoot;
        std::filesystem::path Root;
        std::filesystem::path Assets;

        explicit ScratchAssetEnv(const std::string& tag) {
            OldAssetRoot = FileSystem::GetAssetDirectory();
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::weakly_canonical(std::filesystem::temp_directory_path()) /
                   ("axle_m19_b11_" + tag + "_" + std::to_string(tick));
            Assets = Root / "assets";
            std::filesystem::create_directories(Assets);
            FileSystem::SetAssetDirectory(Assets);
            AssetManager::Init(Assets);
        }

        ~ScratchAssetEnv() {
            AssetManager::Shutdown();
            if (!OldAssetRoot.empty()) {
                FileSystem::SetAssetDirectory(OldAssetRoot);
                AssetManager::Init(OldAssetRoot);
            }
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    struct ImGuiHeadlessContext {
        ImGuiContext* Previous = nullptr;
        ImGuiContext* Context = nullptr;
        ImGuiHeadlessContext() {
            Previous = ImGui::GetCurrentContext();
            Context = ImGui::CreateContext();
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            io.DisplaySize = ImVec2(1440.0f, 900.0f);
            unsigned char* pixels = nullptr;
            int width = 0, height = 0;
            io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
            io.Fonts->SetTexID((ImTextureID)1);
        }
        ~ImGuiHeadlessContext() {
            ImGui::DestroyContext(Context);
            ImGui::SetCurrentContext(Previous);
        }
    };

    std::vector<uint8_t> ReadAllBytes(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }

    bool PoseDiffers(const AnimationPose& a, const AnimationPose& b) {
        const size_t n = std::min(a.Transforms.size(), b.Transforms.size());
        for (size_t i = 0; i < n; ++i) {
            if (glm::length(a.Transforms[i].Translation - b.Transforms[i].Translation) > 1e-4f) return true;
            if (std::abs(std::abs(glm::dot(a.Transforms[i].Rotation, b.Transforms[i].Rotation)) - 1.0f) > 1e-4f) return true;
        }
        return false;
    }

    bool RunCpuTests() {
        const std::filesystem::path fixtures = AXLE_ANIMATION_FIXTURES_DIR;
        ScratchAssetEnv env("cpu");

        // 1. Source probe & character import / reimport / rollback
        const auto probeChar = SkeletalMeshImporter::ProbeSource(fixtures / "HelperSkin.fbx");
        B11_CHECK(probeChar.Valid);
        B11_CHECK(probeChar.HasSkinnedMesh);
        B11_CHECK(probeChar.HasSkeleton);
        B11_CHECK(probeChar.HasClips);
        B11_CHECK(probeChar.BoneCount > 0 && probeChar.ClipCount > 0);

        const auto charDir = env.Assets / "characters" / "helper";
        CharacterImportOptions charOpts;
        charOpts.BaseName = "HelperHero";
        charOpts.ImportClips = true;
        charOpts.CreateStarterController = true;

        CharacterImportResult charRes;
        std::string diag;
        B11_CHECK(SkeletalMeshImporter::ImportCharacterToAssets(fixtures / "HelperSkin.fbx", charDir, charOpts, charRes, &diag));
        B11_CHECK(std::filesystem::exists(charRes.SkeletonPath));
        B11_CHECK(std::filesystem::exists(charRes.GeometryPath));
        B11_CHECK(std::filesystem::exists(charRes.MeshPath));
        B11_CHECK(!charRes.ClipPaths.empty() && std::filesystem::exists(charRes.ClipPaths[0]));
        B11_CHECK(std::filesystem::exists(charRes.ControllerPath));

        B11_CHECK(AssetDSL::PeekAssetKindFromFile(PathToUtf8(charRes.SkeletonPath)) == AssetKind::Skeleton);
        B11_CHECK(AssetDSL::PeekAssetKindFromFile(PathToUtf8(charRes.MeshPath)) == AssetKind::SkeletalMesh);
        B11_CHECK(AssetDSL::PeekAssetKindFromFile(PathToUtf8(charRes.ClipPaths[0])) == AssetKind::AnimationClip);
        B11_CHECK(AssetDSL::PeekAssetKindFromFile(PathToUtf8(charRes.ControllerPath)) == AssetKind::AnimatorController);

        const UUID initialSkelUUID = AssetManager::GetOrCreateMetadata(charRes.SkeletonPath).Handle;
        const UUID initialMeshUUID = AssetManager::GetOrCreateMetadata(charRes.MeshPath).Handle;
        const UUID initialClipUUID = AssetManager::GetOrCreateMetadata(charRes.ClipPaths[0]).Handle;
        B11_CHECK(initialSkelUUID != 0 && initialMeshUUID != 0 && initialClipUUID != 0);

        // Reimport preserves AF-01 UUIDs.
        CharacterImportResult reimportRes;
        B11_CHECK(SkeletalMeshImporter::ImportCharacterToAssets(fixtures / "HelperSkin.fbx", charDir, charOpts, reimportRes, &diag));
        B11_CHECK(AssetManager::GetOrCreateMetadata(reimportRes.SkeletonPath).Handle == initialSkelUUID);
        B11_CHECK(AssetManager::GetOrCreateMetadata(reimportRes.MeshPath).Handle == initialMeshUUID);
        B11_CHECK(AssetManager::GetOrCreateMetadata(reimportRes.ClipPaths[0]).Handle == initialClipUUID);

        // Failed reimport rolls back cleanly and preserves prior ready files.
        const auto savedSkelBytes = ReadAllBytes(charRes.SkeletonPath);
        const auto savedMeshBytes = ReadAllBytes(charRes.MeshPath);
        CharacterImportResult failedRes;
        B11_CHECK(!SkeletalMeshImporter::ImportCharacterToAssets(fixtures / "Malformed.gltf", charDir, charOpts, failedRes, &diag));
        B11_CHECK(!diag.empty());
        B11_CHECK(ReadAllBytes(charRes.SkeletonPath) == savedSkelBytes);
        B11_CHECK(ReadAllBytes(charRes.MeshPath) == savedMeshBytes);

        // 2. Meshless motion import: attach to existing Skeleton & standalone Source Skeleton+Clips
        const auto motionAttachDir = env.Assets / "motions" / "attached";
        MotionImportOptions attachOpts;
        attachOpts.BaseName = "AttachedHelperMove";
        attachOpts.TargetSkeletonPath = charRes.SkeletonPath;
        MotionImportResult attachRes;
        B11_CHECK(SkeletalMeshImporter::ImportMotionToAssets(fixtures / "HelperSkin.fbx", motionAttachDir, attachOpts, attachRes, &diag));
        B11_CHECK(attachRes.AttachedToExistingSkeleton);
        B11_CHECK(!attachRes.ClipPaths.empty() && std::filesystem::exists(attachRes.ClipPaths[0]));
        bool foundSkelOrMeshInAttachDir = false;
        for (const auto& entry : std::filesystem::directory_iterator(motionAttachDir)) {
            if (entry.path().extension() == ".skelgeom") foundSkelOrMeshInAttachDir = true;
            if (entry.path().extension() == ".axleasset") {
                const auto k = AssetDSL::PeekAssetKindFromFile(PathToUtf8(entry.path()));
                if (k == AssetKind::Skeleton || k == AssetKind::SkeletalMesh) foundSkelOrMeshInAttachDir = true;
            }
        }
        B11_CHECK(!foundSkelOrMeshInAttachDir);

        const auto motionStandaloneDir = env.Assets / "motions" / "standalone";
        MotionImportOptions standaloneOpts;
        standaloneOpts.BaseName = "StandaloneMocap";
        MotionImportResult standaloneRes;
        B11_CHECK(SkeletalMeshImporter::ImportMotionToAssets(fixtures / "ConvertedSkin.fbx", motionStandaloneDir, standaloneOpts, standaloneRes, &diag));
        B11_CHECK(!standaloneRes.AttachedToExistingSkeleton);
        B11_CHECK(std::filesystem::exists(standaloneRes.SkeletonPath));
        B11_CHECK(!standaloneRes.ClipPaths.empty() && std::filesystem::exists(standaloneRes.ClipPaths[0]));

        // 3. MakeUniqueAnimatorController preserves overrides and mints distinct AF-01 UUID
        const auto uniqueScene = std::make_unique<Scene>();
        Entity actor = uniqueScene->CreateEntity("UniqueActor");
        auto& actorSkm = actor.AddComponent<SkeletalMeshComponent>();
        std::string meshRef, ctrlRef;
        B11_CHECK(FileSystem::MakeAssetReference(charRes.MeshPath, meshRef));
        B11_CHECK(FileSystem::MakeAssetReference(charRes.ControllerPath, ctrlRef));
        actorSkm.AssetPath = meshRef;
        auto& actorAc = actor.AddComponent<AnimatorComponent>();
        actorAc.ControllerPath = ctrlRef;
        actorAc.FloatOverrides["BlendBias"] = 0.75f;
        B11_CHECK(ResolveAnimationBinding(&actorSkm, &actorAc, PathToUtf8(charRes.MeshPath)));
        const UUID origCtrlUUID = AssetManager::GetOrCreateMetadata(charRes.ControllerPath).Handle;
        B11_CHECK(!actorAc.IsUnique);

        std::string uniqueRef;
        B11_CHECK(MakeUniqueAnimatorController(&actorSkm, actorAc, PathToUtf8(charRes.MeshPath), &uniqueRef, &diag));
        B11_CHECK(actorAc.IsUnique);
        B11_CHECK(!uniqueRef.empty() && uniqueRef != ctrlRef);
        const std::filesystem::path uniqueAbs = FileSystem::ResolveAssetPath(PathFromUtf8(uniqueRef));
        B11_CHECK(std::filesystem::exists(uniqueAbs));
        const UUID uniqueCtrlUUID = AssetManager::GetOrCreateMetadata(uniqueAbs).Handle;
        B11_CHECK(uniqueCtrlUUID != 0 && uniqueCtrlUUID != origCtrlUUID);
        B11_CHECK(actorAc.FloatOverrides["BlendBias"] == 0.75f);

        // 4. Unified 4-mode AnimationStudioPanel host, isolation, throttling & multi-doc lifecycle
        const auto retargetPath = env.Assets / "retarget" / "HelperRetarget.axleasset";
        std::filesystem::create_directories(retargetPath.parent_path());
        AnimationRetargetProfileDefinition rtDef;
        rtDef.SchemaVersion = 1;
        rtDef.Id = GenerateAnimationId();
        rtDef.Name = "HelperRetarget";
        B11_CHECK(FileSystem::MakeAssetReference(standaloneRes.SkeletonPath, rtDef.SourceSkeletonRef));
        B11_CHECK(FileSystem::MakeAssetReference(charRes.SkeletonPath, rtDef.TargetSkeletonRef));
        rtDef.JointMappings.push_back({ GenerateAnimationId(), "Root", "", "Root", "", RetargetChainRole::Root, false });
        B11_CHECK(AnimationAssetCodec::SaveRetargetProfile(PathToUtf8(retargetPath), rtDef, &diag));

        ImGuiHeadlessContext ui;
        AnimationStudioPanel panel;
        panel.SetSceneContext(uniqueScene.get(), nullptr);

        // Context routing across all 5 animation AssetKinds
        B11_CHECK(panel.OpenAsset(charRes.SkeletonPath, &diag));
        B11_CHECK(panel.GetMode() == AnimationStudioMode::Rig);
        B11_CHECK(panel.GetSkeleton() != nullptr);

        B11_CHECK(panel.OpenAsset(charRes.MeshPath, &diag));
        B11_CHECK(panel.GetMode() == AnimationStudioMode::Rig);
        B11_CHECK(panel.MatchesRigContext(charRes.SkeletonPath, panel.GetRigSignature()));

        B11_CHECK(panel.OpenAsset(charRes.ControllerPath, &diag));
        B11_CHECK(panel.GetMode() == AnimationStudioMode::Controller);
        B11_CHECK(panel.MatchesRigContext(charRes.SkeletonPath, panel.GetRigSignature()));

        B11_CHECK(panel.OpenAsset(retargetPath, &diag));
        B11_CHECK(panel.GetMode() == AnimationStudioMode::Retarget);

        B11_CHECK(panel.OpenAsset(charRes.ClipPaths[0], &diag));
        B11_CHECK(panel.GetMode() == AnimationStudioMode::Clip);
        B11_CHECK(!panel.IsSourcePreviewAllocated()); // Leaving Retarget hibernated secondary preview

        // Preview transport + strict isolation from uniqueScene
        AnimationPose editPoseBefore = actorAc.AnimatorInstance->GetCurrentPose();
        int editBusEventsFired = 0;
        uniqueScene->GetEventBus().Subscribe("Footstep", 0, [&](const SceneEvent&) { ++editBusEventsFired; });
        AnimationEventDefinition evDef;
        evDef.Id = GenerateAnimationId();
        evDef.Name = "Footstep";
        evDef.Time = std::min(0.05f, panel.ClipDocument().GetDefinition().Duration * 0.25f);
        B11_CHECK(panel.ClipDocument().AddEvent(evDef));

        panel.SetPreviewTimeSeconds(0.0f);
        AnimationPose poseT0;
        B11_CHECK(panel.GetPreviewPose(poseT0));
        panel.StepFrame(5);
        AnimationPose poseT5;
        B11_CHECK(panel.GetPreviewPose(poseT5));
        if (panel.ClipDocument().GetDefinition().Duration > 0.05f && !panel.ClipDocument().GetDefinition().Channels.empty()) {
            // Depending on fixture keys, advance to mid-clip as well.
            panel.SetPreviewTimeSeconds(panel.ClipDocument().GetDefinition().Duration * 0.5f);
            AnimationPose poseMid;
            B11_CHECK(panel.GetPreviewPose(poseMid));
            B11_CHECK(PoseDiffers(poseT0, poseMid) || PoseDiffers(poseT0, poseT5));
        }

        AnimationPose editPoseAfter = actorAc.AnimatorInstance->GetCurrentPose();
        B11_CHECK(!PoseDiffers(editPoseBefore, editPoseAfter));
        uniqueScene->GetEventBus().Drain(4);
        B11_CHECK(editBusEventsFired == 0);
        B11_CHECK(uniqueScene->GetEventBus().GetPendingEventCount() == 0);
        B11_CHECK(!panel.GetPreviewScene() || panel.GetPreviewScene()->GetEventBus().GetPendingEventCount() == 0);

        // Background throttling invariant: TickBackground increments tick count with zero GPU preview dispatches
        const uint64_t rendersBeforeBg = panel.GetPreviewRenderCount();
        panel.TickBackground();
        panel.TickBackground();
        B11_CHECK(panel.GetBackgroundTickCount() == 2);
        B11_CHECK(panel.GetPreviewRenderCount() == rendersBeforeBg);

        // Multi-document dirty/save/discard lifecycle inside one AnimationStudioPanel tab
        B11_CHECK(panel.ClipDocument().SetClipProperties(
            panel.ClipDocument().GetDefinition().Name,
            panel.ClipDocument().GetDefinition().Duration + 0.1f,
            panel.ClipDocument().GetDefinition().FrameRate,
            panel.ClipDocument().GetDefinition().SkeletonRef,
            panel.ClipDocument().GetDefinition().CompatibilitySignature));
        B11_CHECK(panel.ControllerDocument().SetControllerProperties(
            panel.ControllerDocument().GetDefinition().Name + "_Edited",
            panel.ControllerDocument().GetDefinition().SkeletonRef,
            panel.ControllerDocument().GetDefinition().CompatibilitySignature));
        B11_CHECK(panel.IsClipDirty() && panel.IsControllerDirty() && panel.IsDirty());

        // 5. DocumentGuard wildcard /* tab-close scope & single sub-doc scope
        DocumentGuard guard;
        guard.SetCollector([&]() {
            return std::vector<GuardedDocument>{
                {"animation-studio/1/clip", "Clip", PathFromUtf8(panel.ClipDocument().GetFilePath()),
                    [&] { return panel.IsClipDirty(); },
                    [&](std::string& e) { return panel.SaveClipDocument(&e); },
                    [&](std::string& e) { return panel.DiscardClipChanges(&e); }},
                {"animation-studio/1/controller", "Controller", PathFromUtf8(panel.ControllerDocument().GetFilePath()),
                    [&] { return panel.IsControllerDirty(); },
                    [&](std::string& e) { return panel.SaveControllerDocument(&e); },
                    [&](std::string& e) { return panel.DiscardControllerChanges(&e); }},
                {"animation-studio/1/retarget", "Retarget", PathFromUtf8(panel.RetargetDocument().GetFilePath()),
                    [&] { return panel.IsRetargetDirty(); },
                    [&](std::string& e) { return panel.SaveRetargetDocument(&e); },
                    [&](std::string& e) { return panel.DiscardRetargetChanges(&e); }}
            };
        });

        // Sub-document filter affects ONLY clip, preserving dirty controller
        int clipOpened = 0;
        std::function<void()> openSub = [&]() {
            if (guard.Check("open-clip", "Save or discard clip edits?", openSub, "animation-studio/1/clip")) {
                ++clipOpened;
            }
        };
        openSub();
        B11_CHECK(guard.IsPending() && clipOpened == 0 && guard.Documents().size() == 1);
        B11_CHECK(guard.Resolve(DocumentGuard::Choice::Discard));
        B11_CHECK(clipOpened == 1 && !panel.IsClipDirty() && panel.IsControllerDirty());

        // Dirty both clip + controller again and verify wildcard animation-studio/1/* catches both!
        B11_CHECK(panel.ClipDocument().Modify("EditClipDuration", [](AnimationClipDefinition& d) {
            d.Duration += 0.25f;
            return true;
        }));
        B11_CHECK(panel.IsClipDirty() && panel.IsControllerDirty());
        int tabClosed = 0;
        std::function<void()> closeTab = [&]() {
            if (guard.Check("close-tab", "Save all before close?", closeTab, "animation-studio/1/*")) {
                ++tabClosed;
            }
        };
        closeTab();
        size_t dirtyInGuard = 0;
        for (const auto& doc : guard.Documents()) {
            if (doc.IsDirty && doc.IsDirty()) ++dirtyInGuard;
        }
        B11_CHECK(guard.IsPending() && tabClosed == 0 && guard.Documents().size() == 3 && dirtyInGuard == 2);
        B11_CHECK(guard.Resolve(DocumentGuard::Choice::Save));
        B11_CHECK(tabClosed == 1 && !panel.IsDirty());

        // ValidateSaveTargets rejects two dirty documents pointing at the same file
        std::string conflict;
        bool samePathDirtyA = true, samePathDirtyB = true;
        const std::vector<GuardedDocument> dupDocs = {
            {"a", "DocA", charRes.ClipPaths[0], [&] { return samePathDirtyA; }, {}, {}},
            {"b", "DocB", charRes.ClipPaths[0], [&] { return samePathDirtyB; }, {}, {}}
        };
        B11_CHECK(!DocumentGuard::ValidateSaveTargets(dupDocs, conflict));
        B11_CHECK(conflict.find("same file") != std::string::npos);

        panel.Shutdown();
        std::cout << "[AnimationStudioB11] cpu PASS\n";
        return true;
    }

    bool RunGpuTests(RHIType backend, const std::string& label) {
        const std::filesystem::path fixtures = AXLE_ANIMATION_FIXTURES_DIR;
        ScratchAssetEnv env(label);

        RHIDeviceDesc devDesc;
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.EnableValidation = true;
        devDesc.EnableNRIValidation = true;
        devDesc.Headless = true;
        const uint64_t valErrorsBefore = GetRHIValidationErrorCount();
        B11_CHECK(RHIDevice::Get().Init(devDesc));
        B11_CHECK(RHIDevice::Get().IsNativeReady() && RHIDevice::Get().GetBackend() == backend);

        {
            const auto charDir = env.Assets / "characters" / "gpu_hero";
            CharacterImportOptions opts;
            opts.BaseName = "GpuHero";
            opts.ImportClips = true;
            opts.CreateStarterController = true;

            CharacterImportResult charRes;
            std::string diag;
            B11_CHECK(SkeletalMeshImporter::ImportCharacterToAssets(fixtures / "HelperSkin.fbx", charDir, opts, charRes, &diag));
            B11_CHECK(!charRes.ClipPaths.empty());

            ImGuiHeadlessContext ui;
            AnimationStudioPanel panel;
            panel.SetPreviewSize(256, 192);
            B11_CHECK(panel.OpenAsset(charRes.ClipPaths[0], &diag));

            panel.SetPreviewTimeSeconds(0.0f);
            B11_CHECK(panel.RenderPreviewToTarget());
            B11_CHECK(panel.GetLastPreviewRenderResult().Success);
            B11_CHECK(panel.GetPreviewColorTexture() != nullptr);

            const float midTime = std::max(0.05f, panel.ClipDocument().GetDefinition().Duration * 0.5f);
            panel.SetPreviewTimeSeconds(midTime);
            B11_CHECK(panel.RenderPreviewToTarget());
            B11_CHECK(panel.GetLastPreviewRenderResult().Success);
            B11_CHECK(panel.GetPreviewRenderCount() == 2);

            for (int i = 0; i < 5; ++i) {
                panel.TickBackground();
            }
            B11_CHECK(panel.GetBackgroundTickCount() == 5);
            B11_CHECK(panel.GetPreviewRenderCount() == 2);

            panel.Shutdown();
        }

        RenderService::Get().Shutdown();
        RHIMeshRegistry::Get().Shutdown();
        RHIPipelineCache::Get().Clear();
        RHIMaterial::ReleaseDefaultTextures();
        B11_CHECK(RHIDevice::Get().Shutdown());
        B11_CHECK(GetRHIValidationErrorCount() == valErrorsBefore);
        std::cout << "[AnimationStudioB11] " << label << " PASS\n";
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    Tests::InitializeWorkspace();
    JobSystem::Init(2);

    const std::string mode = (argc >= 2) ? argv[1] : "cpu";
    bool ok = false;
    try {
        if (mode == "cpu") {
            ok = RunCpuTests();
        } else if (mode == "dx12") {
            ok = RunGpuTests(RHIType::Direct3D12, "dx12");
        } else if (mode == "vulkan") {
            ok = RunGpuTests(RHIType::Vulkan, "vulkan");
        } else {
            std::cerr << "Usage: AxleAnimationStudioTests <cpu|dx12|vulkan>\n";
            JobSystem::Shutdown();
            return 2;
        }
    } catch (const std::exception& ex) {
        std::cerr << "[AnimationStudioB11 EXCEPTION] " << ex.what() << "\n";
        ok = false;
    }

    RHIShaderCompiler::Get().Shutdown();
    JobSystem::Shutdown();
    return ok ? 0 : 1;
}
