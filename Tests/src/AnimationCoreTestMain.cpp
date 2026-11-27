#include "AnimationTestHarness.hpp"
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationClip.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/AnimationDocumentCommon.hpp>
#include <Axle/AnimationIK.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/AnimationRetargeter.hpp>
#include <Axle/RetargetEditorDocument.hpp>
#include <Axle/AnimationStateMachine.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/BlendSpace1D.hpp>
#include <Axle/BlendSpace2D.hpp>
#include <Axle/CompiledControllerProgram.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/GeometryTangents.hpp>
#include <Axle/SkeletalMesh.hpp>
#include <Axle/SkeletalMeshImporter.hpp>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <vector>
#include <Axle/AnimationComponents.hpp>

namespace {
    std::atomic<bool> g_TrackSteadyAllocs{ false };
    std::atomic<size_t> g_SteadyAllocCount{ 0 };

    std::shared_ptr<const Axle::AnimationClip> BuildCoreTestClip(
        const Axle::AnimationClipDefinition& def,
        const Axle::Skeleton* rig) {
        auto clip = std::make_shared<Axle::AnimationClip>(def.Name, def.Duration, def.FrameRate);
        clip->SetEvents(def.Events);
        clip->SetSyncMarkers(def.SyncMarkers);
        clip->SetRootMotion(def.RootMotion);
        clip->SetCurves(def.Curves);
        clip->ReplaceChannels(def.Channels, rig);
        return clip;
    }
}

void* operator new(std::size_t size) {
    if (g_TrackSteadyAllocs.load(std::memory_order_relaxed)) {
        g_SteadyAllocCount.fetch_add(1, std::memory_order_relaxed);
    }
    if (size == 0) size = 1;
    void* p = std::malloc(size);
    if (!p) throw std::bad_alloc();
    return p;
}

void* operator new[](std::size_t size) {
    return ::operator new(size);
}

void operator delete(void* ptr) noexcept {
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

void operator delete[](void* ptr) noexcept {
    std::free(ptr);
}

void operator delete[](void* ptr, std::size_t) noexcept {
    std::free(ptr);
}

namespace {

    struct ScratchDir {
        std::filesystem::path Path;

        explicit ScratchDir(const char* prefix) {
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Path = std::filesystem::temp_directory_path() / (std::string(prefix) + "_" + std::to_string(tick));
            std::filesystem::create_directories(Path);
        }

        ~ScratchDir() {
            std::error_code ec;
            std::filesystem::remove_all(Path, ec);
        }
    };

    bool CheckOrthogonalTangent(const glm::vec3& normal, const glm::vec4& tangent) {
        const float nLen = glm::length(normal);
        const float tLen = glm::length(glm::vec3(tangent));
        const float dotNT = glm::dot(glm::normalize(normal), glm::vec3(tangent) / tLen);
        return std::isfinite(nLen) && nLen > 0.99f &&
               std::isfinite(tLen) && std::abs(tLen - 1.0f) < 1e-3f &&
               std::abs(dotNT) < 1e-3f &&
               std::abs(std::abs(tangent.w) - 1.0f) < 1e-3f;
    }

    bool TestVertexLayoutAndCanonicalWeights() {
        using namespace Axle;
        static_assert(sizeof(SkeletalVertex) == 96, "SkeletalVertex must be 96 bytes");
        static_assert(offsetof(SkeletalVertex, Position) == 0);
        static_assert(offsetof(SkeletalVertex, Normal) == 12);
        static_assert(offsetof(SkeletalVertex, Tangent) == 24);
        static_assert(offsetof(SkeletalVertex, TexCoord) == 40);
        static_assert(offsetof(SkeletalVertex, Color) == 48);
        static_assert(offsetof(SkeletalVertex, JointIndices) == 64);
        static_assert(offsetof(SkeletalVertex, JointWeights) == 80);

        SkeletalVertex v;
        v.AddBoneData(2, 0.25f);
        v.AddBoneData(2, 0.25f); // Merge into joint 2 = 0.5
        v.AddBoneData(5, 0.30f);
        v.AddBoneData(7, 0.20f);
        v.NormalizeWeights(0);

        ANIMATION_CHECK(v.JointIndices[0] == 2u && AnimationTests::Near(v.JointWeights[0], 0.5f), "Merged duplicate joint index 2");
        ANIMATION_CHECK(v.JointIndices[3] == 0u && v.JointWeights[3] == 0.0f, "Zero-weight lane canonicalized to joint 0");

        // Zero-weight lane with non-zero joint index must be rejected by Validate()
        SkeletalMeshData invalidData;
        invalidData.Name = "BadLane";
        invalidData.Vertices.resize(3);
        invalidData.Vertices[1].Position.x = 1.0f;
        invalidData.Vertices[2].Position.y = 1.0f;
        for (auto& vert : invalidData.Vertices) {
            vert.JointIndices = glm::uvec4(0u, 3u, 0u, 0u);
            vert.JointWeights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
        }
        invalidData.Indices = { 0u, 1u, 2u };
        std::string diag;
        ANIMATION_CHECK(!invalidData.Validate(&diag), "Zero-weight non-zero joint index rejected by Validate");

        invalidData.Vertices[0].JointIndices[1] = 0u;
        invalidData.Vertices[1].JointIndices[1] = 0u;
        invalidData.Vertices[2].JointIndices[1] = 0u;
        invalidData.Vertices[0].Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 0.25f);
        ANIMATION_CHECK(!invalidData.Validate(&diag), "Invalid tangent handedness rejected by Validate");
        return true;
    }

    bool TestTangentCalculationAndHandedness() {
        using namespace Axle;
        // Right-handed UV triangle -> +1 handedness
        SkeletalMeshData positive;
        positive.Name = "PosTri";
        positive.Vertices.resize(3);
        positive.Vertices[0].Position = { 0.0f, 0.0f, 0.0f }; positive.Vertices[0].TexCoord = { 0.0f, 0.0f };
        positive.Vertices[1].Position = { 1.0f, 0.0f, 0.0f }; positive.Vertices[1].TexCoord = { 1.0f, 0.0f };
        positive.Vertices[2].Position = { 0.0f, 1.0f, 0.0f }; positive.Vertices[2].TexCoord = { 0.0f, 1.0f };
        for (auto& v : positive.Vertices) {
            v.Normal = { 0.0f, 0.0f, 1.0f };
            v.JointWeights = { 1.0f, 0.0f, 0.0f, 0.0f };
        }
        positive.Indices = { 0u, 1u, 2u };
        positive.ComputeTangents();
        ANIMATION_CHECK(CheckOrthogonalTangent(positive.Vertices[0].Normal, positive.Vertices[0].Tangent), "Generated tangent orthogonal");
        ANIMATION_CHECK(positive.Vertices[0].Tangent.w > 0.5f, "Standard UV basis yields +1 handedness");

        // Mirrored UV triangle -> -1 handedness
        SkeletalMeshData mirrored = positive;
        mirrored.Vertices[2].TexCoord = { 0.0f, -1.0f };
        mirrored.ComputeTangents();
        ANIMATION_CHECK(CheckOrthogonalTangent(mirrored.Vertices[0].Normal, mirrored.Vertices[0].Tangent), "Mirrored tangent orthogonal");
        ANIMATION_CHECK(mirrored.Vertices[0].Tangent.w < -0.5f, "Mirrored UV basis yields -1 handedness");

        // Procedural biped carries vertex colors, valid tangents, and structured slot
        SkeletalMeshData biped;
        std::shared_ptr<Skeleton> rig;
        std::vector<std::shared_ptr<AnimationClip>> clips;
        ANIMATION_CHECK(SkeletalMeshImporter::CreateProceduralBiped(biped, rig, clips), "CreateProceduralBiped succeeds");
        ANIMATION_CHECK(biped.MaterialSlots.size() == 1 && biped.MaterialSlots[0].Id == "slot_default" && biped.MaterialSlots[0].Name == "Default",
                        "Procedural biped publishes structured MaterialSlots");
        ANIMATION_CHECK(biped.Submeshes.size() == 1 && biped.Submeshes[0].IndexCount == biped.Indices.size(),
                        "Procedural biped submesh covers index buffer");
        bool sawTint = false;
        for (const auto& vert : biped.Vertices) {
            ANIMATION_CHECK(CheckOrthogonalTangent(vert.Normal, vert.Tangent), "Procedural biped vertex has valid tangent");
            if (vert.Color != glm::vec4(1.0f)) sawTint = true;
        }
        ANIMATION_CHECK(sawTint, "Procedural biped preserves per-part color tint");

        // Reflected FBX and glTF fixtures preserve valid tangents on pure CPU
        const auto fixtures = std::filesystem::path(AXLE_ANIMATION_SOURCE_DIR) / "Tests/Fixtures/Animation";
        std::string err;
        SkeletalMeshData fbxMesh;
        std::shared_ptr<Skeleton> fbxRig;
        std::vector<std::shared_ptr<AnimationClip>> fbxClips;
        ANIMATION_CHECK(SkeletalMeshImporter::LoadFBX(fixtures / "ConvertedSkin.fbx", fbxMesh, fbxRig, fbxClips, &err),
                        "ConvertedSkin.fbx imports cleanly");
        for (const auto& vert : fbxMesh.Vertices) {
            ANIMATION_CHECK(CheckOrthogonalTangent(vert.Normal, vert.Tangent), "Reflected FBX vertex has orthogonal unit tangent");
        }
        ANIMATION_CHECK(!fbxMesh.MaterialSlots.empty() && !fbxMesh.MaterialSlots[0].Id.empty(), "FBX produces structured material slots");

        SkeletalMeshData gltfMesh;
        std::shared_ptr<Skeleton> gltfRig;
        std::vector<std::shared_ptr<AnimationClip>> gltfClips;
        ANIMATION_CHECK(SkeletalMeshImporter::LoadGLTF(fixtures / "Helper.gltf", gltfMesh, gltfRig, gltfClips, &err),
                        "Helper.gltf imports cleanly");
        for (const auto& vert : gltfMesh.Vertices) {
            ANIMATION_CHECK(CheckOrthogonalTangent(vert.Normal, vert.Tangent), "glTF vertex has orthogonal unit tangent");
        }
        return true;
    }

    bool TestGeometryCodecV3AndMaterialSlots() {
        using namespace Axle;
        SkeletalMeshData data;
        data.Name = "CodecV3";
        data.Vertices.resize(3);
        data.Vertices[0].Position = { 0.0f, 0.0f, 0.0f };
        data.Vertices[0].Normal = { 0.0f, 0.0f, 1.0f };
        data.Vertices[0].Tangent = { 1.0f, 0.0f, 0.0f, -1.0f };
        data.Vertices[0].TexCoord = { 0.25f, 0.75f };
        data.Vertices[0].Color = { 0.2f, 0.4f, 0.6f, 0.8f };
        data.Vertices[0].JointIndices = { 1u, 0u, 0u, 0u };
        data.Vertices[0].JointWeights = { 1.0f, 0.0f, 0.0f, 0.0f };
        data.Vertices[1].Position = { 1.0f, 0.0f, 0.0f };
        data.Vertices[1].Normal = { 0.0f, 0.0f, 1.0f };
        data.Vertices[1].JointWeights = { 1.0f, 0.0f, 0.0f, 0.0f };
        data.Vertices[2].Position = { 0.0f, 1.0f, 0.0f };
        data.Vertices[2].Normal = { 0.0f, 0.0f, 1.0f };
        data.Vertices[2].JointWeights = { 1.0f, 0.0f, 0.0f, 0.0f };
        data.Indices = { 0u, 1u, 2u };
        data.MaterialSlots = { { "slot_body", "BodyMat", "materials/body.axlemat" } };
        data.Submeshes = { { 0u, 3u, 0u } };

        std::vector<uint8_t> bytes;
        std::string err, sig;
        ANIMATION_CHECK(AnimationAssetCodec::EncodeGeometry(data, "rig-sig", bytes, &err), "EncodeGeometry v3 succeeds");
        ANIMATION_CHECK(bytes.size() >= 8 && bytes[4] == 3 && bytes[5] == 0 && bytes[6] == 0 && bytes[7] == 0,
                        "Encoded binary header carries version 3");

        SkeletalMeshData decoded;
        ANIMATION_CHECK(AnimationAssetCodec::DecodeGeometry(bytes, decoded, &sig, &err, "rig-sig"), "DecodeGeometry v3 succeeds");
        ANIMATION_CHECK(decoded.Vertices[0].Tangent == data.Vertices[0].Tangent &&
                        decoded.Vertices[0].Color == data.Vertices[0].Color &&
                        decoded.Vertices[0].TexCoord == data.Vertices[0].TexCoord &&
                        decoded.Vertices[0].JointIndices == data.Vertices[0].JointIndices,
                        "96-byte vertex attributes round-trip identically through v3 codec");
        ANIMATION_CHECK(decoded.MaterialSlots == data.MaterialSlots, "Structured MaterialSlot round-trips through binary v3 codec");

        // Reject legacy v1 and v2 versions explicitly
        for (uint8_t oldVer : { uint8_t(1), uint8_t(2) }) {
            auto legacy = bytes;
            legacy[4] = oldVer;
            ANIMATION_CHECK(!AnimationAssetCodec::DecodeGeometry(legacy, decoded, &sig, &err),
                            "Legacy geometry version rejected");
        }

        // Native .axleasset + .skelgeom v3 round-trip, JointBounds, AnimationResourceCache, and legacy rejections
        ScratchDir scratch("axle_anim_core_slots");
        AnimationResourceCache::Get().Clear();
        SkeletonDefinition skelDef;
        skelDef.Id = "skel-id";
        skelDef.Name = "Rig";
        Bone root;
        root.Name = "Root";
        root.ParentID = -1;
        Bone spine;
        spine.Name = "Spine";
        spine.ParentID = 0;
        spine.LocalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        spine.InverseBindMatrix = glm::inverse(spine.LocalTransform);
        skelDef.Bones = { root, spine };
        skelDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(skelDef.Bones);

        SkeletalMeshDefinition meshDef;
        meshDef.Id = "mesh-id";
        meshDef.Name = "Hero";
        meshDef.SkeletonRef = "hero_skel.axleasset";
        meshDef.GeometryRef = "hero.skelgeom";
        meshDef.MaterialSlots = {
            { "slot_armor", "Armor", "materials/armor.axlemat" },
            { "slot_cloth", "Cloth", "materials/cloth.axlemat" }
        };

        AssetDocument encodedDoc, reparsedDoc;
        SkeletalMeshDefinition decodedDef;
        ANIMATION_CHECK(AnimationAssetCodec::EncodeSkeletalMesh(meshDef, encodedDoc) &&
                        AssetDSL::ParseSource(AssetDSL::SerializeDocument(encodedDoc), reparsedDoc) &&
                        AnimationAssetCodec::DecodeSkeletalMesh(reparsedDoc, decodedDef, &err),
                        "Structured MaterialSlots round-trip through AssetDSL");
        ANIMATION_CHECK(decodedDef.MaterialSlots == meshDef.MaterialSlots, "SkeletalMaterialSlot fields preserved");

        // Duplicate material slot ID must fail validation
        SkeletalMeshDefinition badDef = meshDef;
        badDef.MaterialSlots[1].Id = "slot_armor";
        ANIMATION_CHECK(!badDef.Validate(), "Duplicate MaterialSlot Id fails validation");

        // Save .skelgeom v3 with per-joint influence bounds + native .axleasset skeleton & mesh
        meshDef.MaterialSlots = data.MaterialSlots;
        auto bakedRig = BuildAnimationSkeleton(skelDef, &err);
        ANIMATION_CHECK(bakedRig != nullptr, "Build skeleton for joint bounds bake");
        data.SkeletonRef = bakedRig;
        data.ComputeJointInfluenceBounds();
        ANIMATION_CHECK(data.JointBounds.size() == 2 && data.JointBounds[0].Valid && data.JointBounds[1].Valid,
                        "Per-joint local influence bounds computed for active joints");
        const std::string skelPath = (scratch.Path / "hero_skel.axleasset").string();
        const std::string geomPath = (scratch.Path / "hero.skelgeom").string();
        const std::string meshPath = (scratch.Path / "hero_mesh.axleasset").string();
        ANIMATION_CHECK(AnimationAssetCodec::SaveSkeleton(skelPath, skelDef, &err), "Save native skeleton .axleasset");
        ANIMATION_CHECK(AnimationAssetCodec::BakeSkeletalMeshGeometry(geomPath, data,
                                                                      skelDef.CompatibilitySignature, &err), "Bake v3 geometry with JointBounds");
        ANIMATION_CHECK(AnimationAssetCodec::SaveSkeletalMesh(meshPath, meshDef, &err), "Save native skeletal mesh .axleasset");

        auto runtimeMesh = LoadAnimationMesh(meshPath, "", &err);
        ANIMATION_CHECK(runtimeMesh != nullptr && runtimeMesh->GetMaterialSlots().size() == 1 &&
                        runtimeMesh->GetMaterialSlots()[0].DefaultMaterialRef == "materials/body.axlemat",
                        "LoadAnimationMesh resolves native .axleasset + .skelgeom v3");
        ANIMATION_CHECK(runtimeMesh->GetJointBounds().size() == 2 &&
                        runtimeMesh->GetJointBounds()[0].Valid &&
                        runtimeMesh->GetJointBounds()[1].Valid &&
                        AnimationTests::Near(runtimeMesh->GetJointBounds()[0].Min, data.JointBounds[0].Min) &&
                        AnimationTests::Near(runtimeMesh->GetJointBounds()[1].Max, data.JointBounds[1].Max),
                        "Loaded SkeletalMesh preserves .skelgeom v3 per-joint influence bounds");

        // AnimationResourceCache pointer-identity sharing + invalidation on file overwrite
        auto runtimeMesh2 = LoadAnimationMesh(meshPath, "", &err);
        auto cachedRig = LoadAnimationSkeleton(skelPath, "", &err);
        ANIMATION_CHECK(runtimeMesh2.get() == runtimeMesh.get() &&
                        cachedRig.get() == runtimeMesh->GetSkeleton().get() &&
                        AnimationResourceCache::Get().GetCachedCount() >= 2,
                        "AnimationResourceCache shares SkeletalMesh & Skeleton flyweight pointers");

        // Clip resource cache check
        AnimationClipDefinition clipResDef;
        clipResDef.Id = "res-clip"; clipResDef.Name = "Walk"; clipResDef.Duration = 1.0f;
        clipResDef.CompatibilitySignature = skelDef.CompatibilitySignature;
        AnimationChannel clipCh; clipCh.BoneName = "Spine";
        clipCh.Positions = { {0.0f, glm::vec3(0,1,0)}, {1.0f, glm::vec3(0,2,0)} };
        clipResDef.Channels = { clipCh };
        const std::string clipResPath = (scratch.Path / "hero_clip.axleasset").string();
        ANIMATION_CHECK(AnimationAssetCodec::SaveAnimationClip(clipResPath, clipResDef, &err), "Save native clip .axleasset");
        auto cachedClipA = LoadAnimationClipResource(clipResPath, cachedRig, "", &err);
        auto cachedClipB = LoadAnimationClipResource(clipResPath, cachedRig, "", &err);
        ANIMATION_CHECK(cachedClipA && cachedClipA.get() == cachedClipB.get(),
                        "AnimationResourceCache shares AnimationClip pointer across loads");

        // File overwrite invalidates cached SkeletalMesh
        meshDef.MaterialSlots[0].Name = "UpdatedBodyMat";
        ANIMATION_CHECK(AnimationAssetCodec::SaveSkeletalMesh(meshPath, meshDef, &err), "Overwrite skeletal mesh .axleasset");
        auto updatedMesh = LoadAnimationMesh(meshPath, "", &err);
        ANIMATION_CHECK(updatedMesh && updatedMesh.get() != runtimeMesh.get() &&
                        updatedMesh->GetMaterialSlots()[0].Name == "UpdatedBodyMat",
                        "AnimationResourceCache invalidates when .axleasset changes on disk");

        // Negative checks: reject legacy extensions, procedural://biped, and raw DCC paths
        for (const char* legacyMesh : { "hero.skelmesh", "hero.skeletalmesh", "procedural://biped", "hero.gltf" }) {
            if (legacyMesh[0] != 'p') {
                std::ofstream f(scratch.Path / legacyMesh); f << "dummy";
            }
            const std::string arg = legacyMesh[0] == 'p' ? std::string(legacyMesh) : (scratch.Path / legacyMesh).string();
            ANIMATION_CHECK(LoadAnimationMesh(arg, "", &err) == nullptr && !err.empty(),
                            "LoadAnimationMesh rejects legacy/synthetic/raw mesh format");
        }
        {
            std::ofstream f(scratch.Path / "bad.skeleton"); f << "dummy";
            ANIMATION_CHECK(LoadAnimationSkeleton((scratch.Path / "bad.skeleton").string(), "", &err) == nullptr && !err.empty(),
                            "LoadAnimationSkeleton rejects legacy .skeleton");
            std::ofstream f2(scratch.Path / "bad.animclip"); f2 << "dummy";
            ANIMATION_CHECK(LoadAnimationClipResource((scratch.Path / "bad.animclip").string(), cachedRig, "", &err) == nullptr && !err.empty(),
                            "LoadAnimationClipResource rejects legacy .animclip");
            std::ofstream f3(scratch.Path / "bad.animcontroller"); f3 << "dummy";
            ANIMATION_CHECK(LoadAnimationAnimator((scratch.Path / "bad.animcontroller").string(), cachedRig, "", &err) == nullptr && !err.empty(),
                            "LoadAnimationAnimator rejects legacy .animcontroller");
        }
        return true;
    }

    bool TestClipSyncMarkersRootMotionAndKeySampling() {
        using namespace Axle;
        Skeleton rig("LocomotionRig");
        Bone root; root.Name = "Root"; root.ParentID = -1;
        Bone hips; hips.Name = "Hips"; hips.ParentID = 0;
        rig.AddBone(root);
        rig.AddBone(hips);
        ANIMATION_CHECK(rig.RebuildDerivedData(), "Rig rebuild succeeds");

        AnimationClipDefinition clipDef;
        clipDef.Id = "walk-clip";
        clipDef.Name = "Walk";
        clipDef.Duration = 1.0f;
        clipDef.FrameRate = 30.0f;
        clipDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(rig.GetBones());

        AnimationChannel rootCh;
        rootCh.BoneName = "Root";
        rootCh.PositionsInterpolation = AnimationInterpolation::Step;
        rootCh.Positions = {
            { 0.0f, glm::vec3(0.0f, 0.0f, 0.0f) },
            { 0.5f, glm::vec3(2.0f, 0.0f, 0.0f) },
            { 1.0f, glm::vec3(4.0f, 0.0f, 0.0f) }
        };
        clipDef.Channels = { rootCh };
        clipDef.Events = { { "ev-1", "FootstepL", 0.25f, "Left", 1.0f, 1 } };
        clipDef.SyncMarkers = {
            { "mk-1", "LeftFootDown", 0.25f },
            { "mk-2", "RightFootDown", 0.75f }
        };
        clipDef.RootMotion = { RootMotionMode::LocomotionBone, "Hips", true, true, true };

        AssetDocument clipDoc, parsedClipDoc;
        AnimationClipDefinition decodedClip;
        std::string err;
        ANIMATION_CHECK(AnimationAssetCodec::EncodeAnimationClip(clipDef, clipDoc) &&
                        AssetDSL::ParseSource(AssetDSL::SerializeDocument(clipDoc), parsedClipDoc) &&
                        AnimationAssetCodec::DecodeAnimationClip(parsedClipDoc, decodedClip, &err),
                        "Clip with SyncMarkers and RootMotion round-trips through AssetDSL");
        ANIMATION_CHECK(decodedClip == clipDef, "Decoded clip matches authored Events, SyncMarkers, and RootMotion");

        // Compiler preserves SyncMarkers and RootMotion in compiled runtime state machine and extraction snapshot
        AnimatorControllerDefinition ctrlDef;
        ctrlDef.Id = "ctrl-1";
        ctrlDef.Name = "LocomotionCtrl";
        ctrlDef.EntryStateId = "state-walk";
        ctrlDef.CompatibilitySignature = clipDef.CompatibilitySignature;
        StateDefinition walkState;
        walkState.Id = "state-walk";
        walkState.Name = "Walk";
        walkState.NodeType = AnimationNodeType::Clip;
        walkState.MotionAssetRef = "walk.axleasset";
        ctrlDef.States = { walkState };
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "walk.axleasset", BuildCoreTestClip(clipDef, &rig) }
        };

        auto sharedRig = std::make_shared<const Skeleton>(rig);
        auto compiled = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrlDef, sharedRig, "", &err, &clips);
        ANIMATION_CHECK(compiled != nullptr, "Controller compiles with SyncMarkers and RootMotion");
        const auto compiledClip = compiled->GetStates().at("Walk").Clip;
        ANIMATION_CHECK(compiledClip != nullptr &&
                        compiledClip->GetSyncMarkers().size() == 2 &&
                        compiledClip->GetEvents().size() == 1 &&
                        compiledClip->GetRootMotion().Mode == RootMotionMode::LocomotionBone &&
                        compiledClip->GetRootMotion().LocomotionBone == "Hips",
                        "Compiled runtime clip retains Events, SyncMarkers, and RootMotion");

        const auto extracted = AnimationAssetCodec::ExtractDefinitionFromStateMachine(*compiled, &rig, &err);
        ANIMATION_CHECK(extracted.States.size() == 1 &&
                        extracted.States[0].MotionAssetRef == "walk.axleasset" &&
                        extracted.CompatibilitySignature == clipDef.CompatibilitySignature,
                        "Extracted controller retains MotionAssetRef and CompatibilitySignature");

        // Negative validation tests
        AnimationClipDefinition badMarker = clipDef;
        badMarker.SyncMarkers[0].Time = 1.5f;
        ANIMATION_CHECK(!badMarker.Validate(), "Out-of-range SyncMarker time rejected");

        AnimationClipDefinition badRootMotion = clipDef;
        badRootMotion.RootMotion.LocomotionBone.clear();
        ANIMATION_CHECK(!badRootMotion.Validate(), "LocomotionBone RootMotion with empty bone name rejected");

        AnimationClip runtimeBad = *compiledClip;
        RootMotionConfig missingBoneRm{ RootMotionMode::LocomotionBone, "NonExistentBone", false, true, false };
        runtimeBad.SetRootMotion(missingBoneRm);
        ANIMATION_CHECK(!runtimeBad.Validate(&rig), "Runtime clip validation rejects RootMotion missing skeleton bone");

        // Analytic key-boundary sampling check
        AnimationPose pose;
        ANIMATION_CHECK(compiledClip->SamplePose(0.4999f, rig, pose, false) &&
                        AnimationTests::Near(pose.Transforms[0].Translation.x, 0.0f),
                        "Step track holds previous value just before boundary");
        ANIMATION_CHECK(compiledClip->SamplePose(0.5f, rig, pose, false) &&
                        AnimationTests::Near(pose.Transforms[0].Translation.x, 2.0f),
                        "Step track switches at exact key boundary");
        ANIMATION_CHECK(compiledClip->SamplePose(1.0f, rig, pose, false) &&
                        AnimationTests::Near(pose.Transforms[0].Translation.x, 4.0f),
                        "Step track lands cleanly on final key");
        return true;
    }

    bool TestMeshlessFbxAndGltfImportAndDependencies() {
        using namespace Axle;
        ScratchDir scratch("axle_anim_meshless");

        // 1. Pure meshless, skinless ASCII FBX 7.4 (Helper -> Bone, animated X: 2 -> 6 over 1s).
        const auto meshlessFbxPath = scratch.Path / "MeshlessMotion.fbx";
        {
            std::ofstream out(meshlessFbxPath);
            out << "; FBX 7.4.0 project file - minimal meshless test fixture.\n"
                << "FBXHeaderExtension: {\n FBXHeaderVersion: 1003\n FBXVersion: 7400\n}\n"
                << "GlobalSettings: {\n Version: 1000\n Properties70: {\n"
                << "  P: \"UpAxis\", \"int\", \"Integer\", \"\",1\n"
                << "  P: \"UpAxisSign\", \"int\", \"Integer\", \"\",1\n"
                << "  P: \"FrontAxis\", \"int\", \"Integer\", \"\",2\n"
                << "  P: \"FrontAxisSign\", \"int\", \"Integer\", \"\",1\n"
                << "  P: \"CoordAxis\", \"int\", \"Integer\", \"\",0\n"
                << "  P: \"CoordAxisSign\", \"int\", \"Integer\", \"\",1\n"
                << "  P: \"UnitScaleFactor\", \"double\", \"Number\", \"\",100\n"
                << " }\n}\n"
                << "Objects: {\n"
                << " Model: 201, \"Model::Helper\", \"Null\" {\n"
                << "  Version: 232\n  Properties70: { P: \"Lcl Translation\", \"Lcl Translation\", \"\", \"A\",3,0,0 }\n }\n"
                << " Model: 202, \"Model::Bone\", \"LimbNode\" {\n"
                << "  Version: 232\n  Properties70: { P: \"Lcl Translation\", \"Lcl Translation\", \"\", \"A\",2,0,0 }\n }\n"
                << " AnimationStack: 400, \"AnimStack::Stride\", \"\" {\n"
                << "  Properties70: {\n   P: \"LocalStart\", \"KTime\", \"Time\", \"\",0\n   P: \"LocalStop\", \"KTime\", \"Time\", \"\",46186158000\n  }\n }\n"
                << " AnimationLayer: 401, \"AnimLayer::Base\", \"\" { }\n"
                << " AnimationCurveNode: 402, \"AnimCurveNode::T\", \"\" {\n"
                << "  Properties70: {\n   P: \"d|X\", \"Number\", \"\", \"A\",2\n   P: \"d|Y\", \"Number\", \"\", \"A\",0\n   P: \"d|Z\", \"Number\", \"\", \"A\",0\n  }\n }\n"
                << " AnimationCurve: 403, \"AnimCurve::X\", \"\" {\n"
                << "  Default: 2\n  KeyVer: 4008\n  KeyTime: *2 { a: 0,46186158000 }\n  KeyValueFloat: *2 { a: 2,6 }\n"
                << "  KeyAttrFlags: *2 { a: 24836,24836 }\n  KeyAttrDataFloat: *8 { a: 0,0,0,0,0,0,0,0 }\n  KeyAttrRefCount: *2 { a: 1,1 }\n }\n"
                << "}\n"
                << "Connections: {\n"
                << " C: \"OO\",201,0\n C: \"OO\",202,201\n"
                << " C: \"OO\",401,400\n C: \"OO\",402,401\n"
                << " C: \"OP\",402,202,\"Lcl Translation\"\n C: \"OP\",403,402,\"d|X\"\n"
                << "}\n";
        }

        // Reject under full mesh importer (meshless FBX has no mesh)
        SkeletalMeshData unusedMesh;
        std::shared_ptr<Skeleton> fbxSourceRig;
        std::vector<std::shared_ptr<AnimationClip>> fbxClips;
        std::string err;
        ANIMATION_CHECK(!SkeletalMeshImporter::LoadFBX(meshlessFbxPath, unusedMesh, fbxSourceRig, fbxClips, &err),
                        "Meshless FBX cleanly rejected by mesh+skin loader");

        // Publish source skeleton + animation clip via meshless loader
        ANIMATION_CHECK(SkeletalMeshImporter::LoadAnimation(meshlessFbxPath, nullptr, fbxSourceRig, fbxClips, &err),
                        "Meshless FBX publishes validated source rig and clips");
        ANIMATION_CHECK(fbxSourceRig && fbxSourceRig->IsValid() && fbxSourceRig->GetBoneCount() == 2,
                        "Meshless FBX extracted Helper -> Bone hierarchy");
        ANIMATION_CHECK(fbxClips.size() == 1 && fbxClips[0]->GetName() == "Stride",
                        "Meshless FBX extracted Stride stack");
        AnimationPose fbxPose;
        ANIMATION_CHECK(fbxClips[0]->SamplePose(0.5f, *fbxSourceRig, fbxPose, false) &&
                        AnimationTests::Near(fbxPose.Transforms[fbxSourceRig->FindBoneIndex("Bone")].Translation.x, 4.0f),
                        "Meshless FBX clip interpolates Bone.x to midpoint 4.0");

        // Bind meshless FBX onto an existing compatible rig
        std::shared_ptr<Skeleton> dummyOutRig;
        std::vector<std::shared_ptr<AnimationClip>> boundFbxClips;
        ANIMATION_CHECK(SkeletalMeshImporter::LoadAnimation(meshlessFbxPath, fbxSourceRig.get(), dummyOutRig, boundFbxClips, &err),
                        "Meshless FBX binds onto compatible target skeleton");
        ANIMATION_CHECK(!dummyOutRig && boundFbxClips.size() == 1, "Target binding does not emit duplicate skeleton");

        // Negative: incompatible target skeleton (missing bone) & inverted hierarchy
        Skeleton missingBoneRig("MissingBone");
        { Bone b; b.Name = "Helper"; b.ParentID = -1; missingBoneRig.AddBone(b); missingBoneRig.RebuildDerivedData(); }
        ANIMATION_CHECK(!SkeletalMeshImporter::LoadAnimation(meshlessFbxPath, &missingBoneRig, dummyOutRig, boundFbxClips, &err),
                        "Meshless FBX binding rejects target skeleton missing animated bone");

        Skeleton invertedRig("Inverted");
        {
            Bone child; child.Name = "Bone"; child.ParentID = -1; invertedRig.AddBone(child);
            Bone parent; parent.Name = "Helper"; parent.ParentID = 0; invertedRig.AddBone(parent);
            invertedRig.RebuildDerivedData();
        }
        ANIMATION_CHECK(!SkeletalMeshImporter::LoadAnimation(meshlessFbxPath, &invertedRig, dummyOutRig, boundFbxClips, &err),
                        "Meshless FBX binding rejects inverted bone hierarchy");

        // 2. Pure meshless, skinless glTF 2.0 (Root -> Tip, translation Y: 0 -> 2 over 1s).
        const auto meshlessBinPath = scratch.Path / "motion.bin";
        const auto meshlessGltfPath = scratch.Path / "MeshlessMotion.gltf";
        {
            float times[2] = { 0.0f, 1.0f };
            float vals[6] = { 0.0f, 1.0f, 0.0f, 0.0f, 3.0f, 0.0f };
            std::ofstream bin(meshlessBinPath, std::ios::binary);
            bin.write(reinterpret_cast<const char*>(times), sizeof(times));
            bin.write(reinterpret_cast<const char*>(vals), sizeof(vals));

            std::ofstream gltf(meshlessGltfPath);
            gltf << R"({
  "asset": { "version": "2.0" },
  "scene": 0,
  "scenes": [ { "nodes": [ 0 ] } ],
  "nodes": [
    { "name": "Root", "children": [ 1 ] },
    { "name": "Tip", "translation": [ 0, 1, 0 ] }
  ],
  "buffers": [ { "uri": "motion.bin", "byteLength": 32 } ],
  "bufferViews": [
    { "buffer": 0, "byteOffset": 0, "byteLength": 8 },
    { "buffer": 0, "byteOffset": 8, "byteLength": 24 }
  ],
  "accessors": [
    { "bufferView": 0, "componentType": 5126, "count": 2, "type": "SCALAR", "min": [0], "max": [1] },
    { "bufferView": 1, "componentType": 5126, "count": 2, "type": "VEC3" }
  ],
  "animations": [
    {
      "name": "ReachUp",
      "samplers": [ { "input": 0, "interpolation": "LINEAR", "output": 1 } ],
      "channels": [ { "sampler": 0, "target": { "node": 1, "path": "translation" } } ]
    }
  ]
})";
        }

        std::shared_ptr<Skeleton> gltfRig;
        std::vector<std::shared_ptr<AnimationClip>> gltfClips;
        ANIMATION_CHECK(!SkeletalMeshImporter::LoadGLTF(meshlessGltfPath, unusedMesh, gltfRig, gltfClips, &err),
                        "Meshless glTF cleanly rejected by mesh+skin loader");
        ANIMATION_CHECK(SkeletalMeshImporter::LoadAnimation(meshlessGltfPath, nullptr, gltfRig, gltfClips, &err),
                        "Meshless glTF publishes validated source rig and ReachUp clip");
        ANIMATION_CHECK(gltfRig && gltfRig->GetBoneCount() == 2 && gltfClips.size() == 1 && gltfClips[0]->GetName() == "ReachUp",
                        "Meshless glTF rig and clip properties extracted");
        AnimationPose gltfPose;
        ANIMATION_CHECK(gltfClips[0]->SamplePose(0.5f, *gltfRig, gltfPose, false) &&
                        AnimationTests::Near(gltfPose.Transforms[1].Translation.y, 2.0f),
                        "Meshless glTF clip samples interpolated Tip.y = 2.0");

        std::vector<std::shared_ptr<AnimationClip>> boundGltfClips;
        ANIMATION_CHECK(SkeletalMeshImporter::LoadAnimation(meshlessGltfPath, gltfRig.get(), dummyOutRig, boundGltfClips, &err),
                        "Meshless glTF attaches cleanly to target rig");

        // 3. Enumerate typed dependency edges cleanly separated between Runtime and Authoring provenance.
        SkeletalMeshDefinition meshDef;
        meshDef.Id = "m1"; meshDef.Name = "HeroMesh";
        meshDef.SkeletonRef = "Hero_Rig.axleasset";
        meshDef.GeometryRef = "Hero_Mesh.axlebin";
        meshDef.SourceImportPath = "raw/Hero.fbx";
        meshDef.MaterialSlots = {
            { "slot_body", "Body", "Materials/Body.axleasset" },
            { "slot_weapon", "Weapon", "" }
        };
        std::vector<AnimationDependencyEdge> edges;
        EnumerateSkeletalMeshDependencies(meshDef, edges);
        ANIMATION_CHECK(edges.size() == 4, "SkeletalMesh enumerates skeleton, geometry, default material and source provenance edges");
        ANIMATION_CHECK(edges[0].TargetKind == AnimationDependencyKind::Skeleton && edges[0].RequiredForRuntime, "Skeleton edge required");
        ANIMATION_CHECK(edges[1].TargetKind == AnimationDependencyKind::SkeletalGeometry && edges[1].RequiredForRuntime, "Geometry edge required");
        ANIMATION_CHECK(edges[2].TargetKind == AnimationDependencyKind::Material && edges[2].RequiredForRuntime, "Default material edge emitted");
        ANIMATION_CHECK(edges[3].TargetKind == AnimationDependencyKind::SourceImport && !edges[3].RequiredForRuntime, "Source import provenance marked authoring-only");

        AnimatorControllerDefinition ctrlDef;
        ctrlDef.Id = "c1"; ctrlDef.Name = "HeroCtrl"; ctrlDef.SkeletonRef = "Hero_Rig.axleasset";
        StateDefinition sClip{ "s1", "Idle", AnimationNodeType::Clip, "Animations/Idle.axleasset" };
        StateDefinition sInline{ "s2", "Inline", AnimationNodeType::Clip, "inline:pose" };
        ctrlDef.States = { sClip, sInline };
        EnumerateAnimatorControllerDependencies(ctrlDef, edges);
        ANIMATION_CHECK(edges.size() == 2 && edges[1].TargetReference == "Animations/Idle.axleasset" &&
                        edges[1].TargetKind == AnimationDependencyKind::AnimationClip,
                        "Controller dependency enumeration resolves external clips and skips inline: refs");
        return true;
    }

    static std::shared_ptr<Axle::Skeleton> BuildBatch3TestRig() {
        using namespace Axle;
        auto rig = std::make_shared<Skeleton>("Batch3Rig");
        Bone root;
        root.ID = 0; root.Name = "Root"; root.ParentID = -1;
        root.HasExplicitBindTRS = true;
        root.BindTranslation = glm::vec3(0.0f);
        root.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        root.BindScale = glm::vec3(1.0f);
        root.LocalTransform = glm::mat4(1.0f);
        root.InverseBindMatrix = glm::mat4(1.0f);
        rig->AddBone(root);

        Bone spine;
        spine.ID = 1; spine.Name = "Spine"; spine.ParentID = 0;
        spine.HasExplicitBindTRS = true;
        spine.BindTranslation = glm::vec3(0.0f, 1.0f, 0.0f);
        spine.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        spine.BindScale = glm::vec3(1.0f);
        spine.LocalTransform = glm::translate(glm::mat4(1.0f), spine.BindTranslation);
        spine.InverseBindMatrix = glm::inverse(spine.LocalTransform);
        rig->AddBone(spine);

        Bone arm;
        arm.ID = 2; arm.Name = "UpperArm"; arm.ParentID = 1;
        arm.HasExplicitBindTRS = true;
        arm.BindTranslation = glm::vec3(0.5f, 0.5f, 0.0f);
        arm.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        arm.BindScale = glm::vec3(1.0f);
        arm.LocalTransform = glm::translate(glm::mat4(1.0f), arm.BindTranslation);
        arm.InverseBindMatrix = glm::inverse(arm.LocalTransform * spine.LocalTransform);
        rig->AddBone(arm);

        rig->RebuildDerivedData();
        return rig;
    }

    static std::shared_ptr<Axle::AnimationClip> MakeLinearBoneClip(
        const char* name, float duration, const char* boneName,
        glm::vec3 startPos, glm::vec3 endPos,
        glm::quat startRot = glm::quat(1, 0, 0, 0),
        glm::quat endRot = glm::quat(1, 0, 0, 0),
        glm::vec3 startScale = glm::vec3(1.0f),
        glm::vec3 endScale = glm::vec3(1.0f)) {
        using namespace Axle;
        auto clip = std::make_shared<AnimationClip>(name, duration, 30.0f);
        AnimationChannel ch;
        ch.BoneName = boneName;
        ch.Positions = { { 0.0f, startPos }, { duration, endPos } };
        ch.Rotations = { { 0.0f, glm::normalize(startRot) }, { duration, glm::normalize(endRot) } };
        ch.Scales = { { 0.0f, startScale }, { duration, endScale } };
        clip->AddChannel(ch);
        return clip;
    }

    bool TestBlendSpace2DTriangulationAndSyncMarkers() {
        using namespace Axle;
        auto rig = BuildBatch3TestRig();

        // Duplicate rejection & non-finite rejection.
        auto clipA = MakeLinearBoneClip("Idle", 1.0f, "Spine", glm::vec3(0, 1, 0), glm::vec3(0, 1, 0));
        auto clipB = MakeLinearBoneClip("Fwd", 1.0f, "Spine", glm::vec3(0, 1, 1), glm::vec3(0, 1, 1));
        auto clipC = MakeLinearBoneClip("Right", 1.0f, "Spine", glm::vec3(1, 1, 0), glm::vec3(1, 1, 0));
        auto clipD = MakeLinearBoneClip("BackLeft", 1.0f, "Spine", glm::vec3(-1, 1, -1), glm::vec3(-1, 1, -1));

        BlendSpace2D bs("Locomotion2D");
        std::string diag;
        ANIMATION_CHECK(bs.AddPoint(glm::vec2(0.0f, 0.0f), clipA, "p0", &diag), "Add point 0");
        ANIMATION_CHECK(!bs.AddPoint(glm::vec2(0.0f, 0.0f), clipB, "dup", &diag) && !diag.empty(),
                        "BlendSpace2D rejects duplicate 2D coordinate");
        ANIMATION_CHECK(bs.AddPoint(glm::vec2(0.0f, 1.0f), clipB, "p1", &diag), "Add point 1");
        ANIMATION_CHECK(bs.AddPoint(glm::vec2(1.0f, 0.0f), clipC, "p2", &diag), "Add point 2");
        ANIMATION_CHECK(bs.AddPoint(glm::vec2(-1.0f, -1.0f), clipD, "p3", &diag), "Add point 3");
        ANIMATION_CHECK(!bs.IsCollinear() && !bs.GetTriangles().empty(), "2D Delaunay triangulation built");

        auto verifyWeights = [&](glm::vec2 q) {
            const auto w = bs.EvaluateWeights(q);
            float sum = 0.0f;
            for (const auto& sw : w) {
                if (!std::isfinite(sw.Weight) || sw.Weight < 0.0f) return false;
                sum += sw.Weight;
            }
            return !w.empty() && std::abs(sum - 1.0f) < 1e-4f;
        };
        ANIMATION_CHECK(verifyWeights(glm::vec2(0.25f, 0.25f)), "Interior triangle barycentric weights sum to 1");
        ANIMATION_CHECK(verifyWeights(glm::vec2(5.0f, 2.0f)), "Exterior hull projection weights remain finite and normalized to 1");

        // Pose verification at exact interior blend point (0.25, 0.25) -> 0.5*Idle + 0.25*Fwd + 0.25*Right => Spine z=0.25, x=0.25
        AnimationPose outPose;
        bs.SamplePose(glm::vec2(0.25f, 0.25f), 0.0f, true, *rig, outPose, true);
        ANIMATION_CHECK(AnimationTests::Near(outPose.Transforms[1].Translation.x, 0.25f, 1e-4f) &&
                        AnimationTests::Near(outPose.Transforms[1].Translation.z, 0.25f, 1e-4f),
                        "2D barycentric pose blend matches analytic coordinates");

        // Collinear handling: 3 points along Y = 2X
        BlendSpace2D col("Collinear2D");
        col.AddPoint(glm::vec2(0.0f, 0.0f), clipA);
        col.AddPoint(glm::vec2(1.0f, 2.0f), clipB);
        col.AddPoint(glm::vec2(2.0f, 4.0f), clipC);
        ANIMATION_CHECK(col.IsCollinear(), "Collinear points trigger stable line projection");
        const auto cw = col.EvaluateWeights(glm::vec2(0.5f, 1.0f));
        ANIMATION_CHECK(cw.size() == 2 && AnimationTests::Near(cw[0].Weight, 0.5f, 1e-4f) &&
                        AnimationTests::Near(cw[1].Weight, 0.5f, 1e-4f),
                        "Collinear segment midpoint yields exact 0.5/0.5 weights");

        // SyncMarker phase alignment: two clips of differing duration & skewed marker times.
        auto walkClip = MakeLinearBoneClip("Walk", 2.0f, "Spine", glm::vec3(0, 1, 0), glm::vec3(0, 1, 2));
        walkClip->SetSyncMarkers({ { "m1", "LeftFoot", 0.2f }, { "m2", "RightFoot", 1.4f } });
        auto runClip = MakeLinearBoneClip("Run", 1.0f, "Spine", glm::vec3(0, 1, 0), glm::vec3(0, 1, 4));
        runClip->SetSyncMarkers({ { "m3", "LeftFoot", 0.5f }, { "m4", "RightFoot", 0.9f } });

        const AnimationClip* clipsPtr[2] = { walkClip.get(), runClip.get() };
        const float eqWeights[2] = { 0.5f, 0.5f };
        float outTimes[2]{};
        float blendedDur = 0.0f;
        // Walk segFracs: [0.2->1.4]=1.2/2=0.6, [1.4->2.2]=0.8/2=0.4. Run segFracs: [0.5->0.9]=0.4, [0.9->1.5]=0.6.
        // Average segFracs: seg0=0.5, seg1=0.5 -> at phase 0.5 BOTH clips must hit RightFoot (1.4s and 0.9s)!
        BlendSpace2D::ComputeSyncAlignedTimes(clipsPtr, eqWeights, 2, 0.5, true, true, outTimes, blendedDur);
        ANIMATION_CHECK(AnimationTests::Near(outTimes[0], 1.4f, 1e-3f) &&
                        AnimationTests::Near(outTimes[1], 0.9f, 1e-3f),
                        "SyncMarker alignment aligns asymmetric LeftFoot/RightFoot phases at marker seam");
        BlendSpace2D::ComputeSyncAlignedTimes(clipsPtr, eqWeights, 2, 0.0, true, true, outTimes, blendedDur);
        ANIMATION_CHECK(AnimationTests::Near(outTimes[0], 0.2f, 1e-3f) &&
                        AnimationTests::Near(outTimes[1], 0.5f, 1e-3f),
                        "SyncMarker phase 0 aligns both clips on first common marker");

        // Incompatible markers -> deterministic normalized phase fallback (Walk=2.0 -> 1.0, Run=1.0 -> 0.5 at phase=0.5)
        auto unalignedClip = MakeLinearBoneClip("Sprint", 1.0f, "Spine", glm::vec3(0, 1, 0), glm::vec3(0, 1, 6));
        unalignedClip->SetSyncMarkers({ { "x1", "Other", 0.25f } });
        const AnimationClip* fallbackPtr[2] = { walkClip.get(), unalignedClip.get() };
        BlendSpace2D::ComputeSyncAlignedTimes(fallbackPtr, eqWeights, 2, 0.5, true, true, outTimes, blendedDur);
        ANIMATION_CHECK(AnimationTests::Near(outTimes[0], 1.0f, 1e-4f) &&
                        AnimationTests::Near(outTimes[1], 0.5f, 1e-4f),
                        "Incompatible marker sequences fall back to normalized phase deterministically");
        return true;
    }

    bool TestCompiledProgramAnyStateConditionGroupsAndLayers() {
        using namespace Axle;
        auto rig = BuildBatch3TestRig();

        AnimationClipDefinition idleDef;
        idleDef.Id = "idle"; idleDef.Name = "Idle"; idleDef.Duration = 1.0f; idleDef.FrameRate = 30.0f;
        {
            AnimationChannel ch; ch.BoneName = "Root";
            ch.Positions = { { 0.0f, glm::vec3(0, 0, 0) }, { 1.0f, glm::vec3(0, 0, 0) } };
            idleDef.Channels.push_back(ch);
            AnimationChannel chArm; chArm.BoneName = "UpperArm";
            chArm.Positions = { { 0.0f, glm::vec3(0.5f, 0.5f, 0.0f) }, { 1.0f, glm::vec3(0.5f, 0.5f, 0.0f) } };
            idleDef.Channels.push_back(chArm);
        }

        AnimationClipDefinition walkDef;
        walkDef.Id = "walk"; walkDef.Name = "Walk"; walkDef.Duration = 1.0f; walkDef.FrameRate = 30.0f;
        walkDef.RootMotion.Mode = RootMotionMode::RootBone;
        walkDef.RootMotion.ExtractTranslationZ = true;
        {
            AnimationChannel ch; ch.BoneName = "Root";
            ch.Positions = { { 0.0f, glm::vec3(0, 0, 0) }, { 1.0f, glm::vec3(0, 0, 4.0f) } };
            walkDef.Channels.push_back(ch);
            AnimationChannel chSpine; chSpine.BoneName = "Spine";
            chSpine.Positions = { { 0.0f, glm::vec3(0, 2.0f, 0) }, { 1.0f, glm::vec3(0, 2.0f, 0) } };
            walkDef.Channels.push_back(chSpine);
        }

        AnimationClipDefinition jumpDef;
        jumpDef.Id = "jump"; jumpDef.Name = "Jump"; jumpDef.Duration = 1.0f; jumpDef.FrameRate = 30.0f;
        {
            AnimationChannel ch; ch.BoneName = "Spine";
            ch.Positions = { { 0.0f, glm::vec3(0, 3.0f, 0) }, { 1.0f, glm::vec3(0, 3.0f, 0) } };
            jumpDef.Channels.push_back(ch);
        }

        AnimationClipDefinition additiveRefDef;
        additiveRefDef.Id = "add_ref"; additiveRefDef.Name = "AddRef"; additiveRefDef.Duration = 1.0f; additiveRefDef.FrameRate = 30.0f;
        {
            AnimationChannel ch; ch.BoneName = "UpperArm";
            ch.Positions = { { 0.0f, glm::vec3(0.5f, 0.5f, 0.0f) }, { 1.0f, glm::vec3(0.5f, 0.5f, 0.0f) } };
            additiveRefDef.Channels.push_back(ch);
        }

        AnimationClipDefinition additiveClipDef;
        additiveClipDef.Id = "add_clip"; additiveClipDef.Name = "AddLean"; additiveClipDef.Duration = 1.0f; additiveClipDef.FrameRate = 30.0f;
        {
            AnimationChannel ch; ch.BoneName = "UpperArm";
            ch.Positions = { { 0.0f, glm::vec3(1.5f, 0.5f, 0.0f) }, { 1.0f, glm::vec3(1.5f, 0.5f, 0.0f) } };
            additiveClipDef.Channels.push_back(ch);
        }

        AnimationClipDefinition reloadClipDef;
        reloadClipDef.Id = "reload_clip"; reloadClipDef.Name = "Reload"; reloadClipDef.Duration = 0.5f; reloadClipDef.FrameRate = 30.0f;
        reloadClipDef.Events = { { "ev-reload", "MagazineOut", 0.25f, "mag", 1.0f, 7 } };
        {
            AnimationChannel ch; ch.BoneName = "UpperArm";
            ch.Positions = { { 0.0f, glm::vec3(2.5f, 0.5f, 0.0f) }, { 0.5f, glm::vec3(2.5f, 0.5f, 0.0f) } };
            reloadClipDef.Channels.push_back(ch);
        }

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "ctrl-b3"; ctrl.Name = "CombatCtrl";
        ctrl.EntryStateId = "s-idle";
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:idle", BuildCoreTestClip(idleDef, rig.get()) },
            { "inline:walk", BuildCoreTestClip(walkDef, rig.get()) },
            { "inline:jump", BuildCoreTestClip(jumpDef, rig.get()) },
            { "inline:add_ref", BuildCoreTestClip(additiveRefDef, rig.get()) },
            { "inline:add_clip", BuildCoreTestClip(additiveClipDef, rig.get()) },
            { "inline:reload", BuildCoreTestClip(reloadClipDef, rig.get()) }
        };
        ctrl.Parameters = {
            { "p-speed", "Speed", AnimatorParameterType::Float, 0.0f, 0.2f },
            { "p-grounded", "Grounded", AnimatorParameterType::Bool, true, 0.0f },
            { "p-jump", "JumpTrigger", AnimatorParameterType::Trigger, false, 0.0f },
            { "p-addw", "AdditiveWeight", AnimatorParameterType::Float, 1.0f, 0.0f }
        };
        ctrl.States = {
            { "s-idle", "Idle", AnimationNodeType::Clip, "inline:idle", 1.0f, true },
            { "s-walk", "Walk", AnimationNodeType::Clip, "inline:walk", 1.0f, true },
            { "s-jump", "Jump", AnimationNodeType::Clip, "inline:jump", 1.0f, false }
        };

        // Transition OR-of-AND: (Speed > 5 && Grounded) OR (JumpTrigger) -> Walk
        TransitionDefinition trWalk;
        trWalk.Id = "tr-walk"; trWalk.FromState = "s-idle"; trWalk.ToState = "s-walk";
        trWalk.CrossfadeSeconds = 0.2f; trWalk.Priority = 1;
        trWalk.ConditionGroups = {
            { { { "p-speed", ConditionOperator::Greater, 5.0f }, { "p-grounded", ConditionOperator::IsTrue, true } } },
            { { { "p-jump", ConditionOperator::Triggered, false } } }
        };

        // AnyState transition with AllowInterruption & Priority 10 -> Jump when !Grounded
        TransitionDefinition trAnyJump;
        trAnyJump.Id = "tr-any-jump"; trAnyJump.ToState = "s-jump";
        trAnyJump.IsAnyState = true; trAnyJump.CanTransitionToSelf = false; trAnyJump.AllowInterruption = true;
        trAnyJump.CrossfadeSeconds = 0.05f; trAnyJump.Priority = 10;
        trAnyJump.ConditionGroups = { { { { "p-grounded", ConditionOperator::IsFalse, false } } } };
        ctrl.Transitions = { trWalk, trAnyJump };

        // UpperArm AvatarMask + Additive Layer + High/Low OneShotActions
        AvatarMaskDefinition armMask;
        armMask.Id = "mask-arm"; armMask.Name = "ArmOnly"; armMask.DefaultIncluded = false;
        armMask.BoneWeights = { { "UpperArm", 1.0f } };
        ctrl.Masks.push_back(armMask);

        AnimationLayerDefinition addLayer;
        addLayer.Id = "layer-add"; addLayer.Name = "UpperAdditive";
        addLayer.Mode = AnimationLayerMode::Additive;
        addLayer.DefaultWeight = 1.0f;
        addLayer.WeightParameter = "p-addw";
        addLayer.MaskId = "mask-arm";
        addLayer.ClipRef = "inline:add_clip";
        addLayer.ReferencePoseClipRef = "inline:add_ref";
        ctrl.Layers.push_back(addLayer);

        AnimationLayerDefinition upperLayer;
        upperLayer.Id = "layer-upper"; upperLayer.Name = "UpperOverride";
        upperLayer.Mode = AnimationLayerMode::Override;
        upperLayer.DefaultWeight = 1.0f;
        upperLayer.MaskId = "mask-arm";
        ctrl.Layers.push_back(upperLayer);

        OneShotActionDefinition lowAction;
        lowAction.Id = "act-low"; lowAction.Name = "LowWave"; lowAction.ClipRef = "inline:add_clip";
        lowAction.LayerId = "layer-upper"; lowAction.Priority = 1;
        lowAction.FadeInSeconds = 0.0f; lowAction.FadeOutSeconds = 0.05f;

        OneShotActionDefinition highReload;
        highReload.Id = "act-reload"; highReload.Name = "Reload"; highReload.ClipRef = "inline:reload";
        highReload.LayerId = "layer-upper"; highReload.Priority = 5;
        highReload.FadeInSeconds = 0.0f; highReload.FadeOutSeconds = 0.05f; highReload.EmitGameplayEvents = true;
        ctrl.Actions = { lowAction, highReload };

        std::string diag;
        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", &diag, &clips);
        ANIMATION_CHECK(sm && diag.empty(), "Compiled controller with AnyState, ConditionGroups, Mask, Layer & Actions");
        Animator animator(rig);
        animator.SetStateMachine(sm);

        // Verify pure group 0 matches without consuming Group 1 JumpTrigger (since JumpTrigger wasn't set anyway).
        animator.SetTrigger("JumpTrigger");
        // Both Group 0 is false (Speed=0) and Group 1 is true (JumpTrigger) -> Group 1 wins and consumes trigger.
        animator.Update(0.05f);
        ANIMATION_CHECK(animator.IsTransitioning() && !animator.PeekTrigger("JumpTrigger"),
                        "OR-of-AND group wins and atomically consumes winning Trigger");

        // During ongoing crossfade Idle->Walk, AnyState with AllowInterruption preempts smoothly to Jump!
        animator.SetBool("Grounded", false);
        animator.Update(0.02f);
        ANIMATION_CHECK(animator.IsTransitioning(), "Interruptible AnyState transition preempts crossfade");
        animator.Update(0.1f);
        ANIMATION_CHECK(animator.GetCurrentStateName() == "Jump", "Completed AnyState transition landed in Jump");

        // AnyState retrigger guard: Jump -> Jump must NOT re-trigger while CanTransitionToSelf == false!
        animator.Update(0.05f);
        ANIMATION_CHECK(!animator.IsTransitioning() && animator.GetCurrentStateName() == "Jump",
                        "AnyState retrigger guard prevents self loop");

        // Restore Grounded -> go to Walk and check RootMotion compensation + Additive layer (+1.0 on UpperArm.x = 1.5)!
        animator.SetBool("Grounded", true);
        sm->SetCurrentState("Walk", 0.0f);
        animator.Update(0.25f);
        const auto rmDelta = animator.ConsumeRootMotionDelta();
        ANIMATION_CHECK(AnimationTests::Near(rmDelta.LocalTranslation.z, 1.0f, 1e-3f) && rmDelta.HasMotion,
                        "Walk extracted +1.0m Z root motion delta over 0.25s");
        ANIMATION_CHECK(AnimationTests::Near(animator.GetCurrentPose().Transforms[0].Translation.z, 0.0f, 1e-4f),
                        "Root motion channel compensated to bind pose on visual Root joint");
        ANIMATION_CHECK(AnimationTests::Near(animator.GetCurrentPose().Transforms[1].Translation.y, 2.0f, 1e-4f),
                        "Spine masked out of ArmOnly layer stays driven by Walk base motion");
        ANIMATION_CHECK(AnimationTests::Near(animator.GetCurrentPose().Transforms[2].Translation.x, 1.5f, 1e-4f),
                        "Additive layer shifts UpperArm (+1.0 on X -> 1.5)");

        // One-shot action commands: priority arbitration, generation cancel, and gameplay event emission.
        auto rLow = animator.TriggerAction("LowWave");
        ANIMATION_CHECK(rLow.Status == ActionCommandStatus::Accepted, "LowWave accepted");
        auto rReject = animator.TriggerAction("LowWave");
        ANIMATION_CHECK(rReject.Status == ActionCommandStatus::RejectedLowerOrEqualPriority &&
                        animator.IsActionActive(rLow.PlaybackHandle),
                        "Equal priority action rejected while active");
        auto rHigh = animator.TriggerAction("Reload");
        ANIMATION_CHECK(rHigh.Status == ActionCommandStatus::Accepted && rHigh.PlaybackHandle != rLow.PlaybackHandle,
                        "Higher priority Reload interrupts LowWave cleanly");
        animator.Update(0.3f); // Crosses 0.25s MagazineOut event and drives UpperArm to 2.5
        ANIMATION_CHECK(AnimationTests::Near(animator.GetCurrentPose().Transforms[2].Translation.x, 2.5f, 1e-3f),
                        "Active Reload action overrides masked UpperArm pose");
        const auto& events = animator.GetCommittedEvents();
        ANIMATION_CHECK(events.size() == 1 && events[0].EventName == "MagazineOut" && events[0].FromAction,
                        "Active Reload emitted MagazineOut gameplay event once");
        auto cancelWrong = animator.CancelAction(rLow.PlaybackHandle);
        ANIMATION_CHECK(cancelWrong.Status == ActionCommandStatus::RejectedNotFound, "Stale/interrupted action handle rejected on cancel");
        auto cancelOk = animator.CancelAction(rHigh.PlaybackHandle);
        ANIMATION_CHECK(cancelOk.Status == ActionCommandStatus::Cancelled, "Active Reload cancelled cleanly");
        return true;
    }

    bool TestFlyweightSharingLayoutHashAndZeroAllocSteadyState() {
        using namespace Axle;
        auto rig = BuildBatch3TestRig();

        AnimationClipDefinition c1, c2;
        c1.Id = "c1"; c1.Name = "W1"; c1.Duration = 1.0f;
        c1.SyncMarkers = { { "m1", "Foot", 0.2f } };
        c1.Channels = { MakeLinearBoneClip("W1", 1.0f, "Spine", glm::vec3(0, 1, 0), glm::vec3(0, 2, 0))->GetChannels()[0] };
        c2.Id = "c2"; c2.Name = "W2"; c2.Duration = 2.0f;
        c2.SyncMarkers = { { "m2", "Foot", 0.4f } };
        c2.Channels = { MakeLinearBoneClip("W2", 2.0f, "Spine", glm::vec3(0, 1, 0), glm::vec3(0, 3, 0))->GetChannels()[0] };

        AnimatorControllerDefinition def;
        def.Id = "flyweight-ctrl"; def.Name = "FlyCtrl"; def.EntryStateId = "s-2d";
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:w1", BuildCoreTestClip(c1, rig.get()) },
            { "inline:w2", BuildCoreTestClip(c2, rig.get()) }
        };
        def.Parameters = { { "px", "X", AnimatorParameterType::Float, 0.5f }, { "py", "Y", AnimatorParameterType::Float, 0.0f } };
        StateDefinition st;
        st.Id = "s-2d"; st.Name = "Move2D"; st.NodeType = AnimationNodeType::BlendSpace2D;
        st.BlendParameterX = "px"; st.BlendParameterY = "py";
        st.GraphPosition = glm::vec2(10.0f, 20.0f);
        st.BlendPoints = {
            { 0.0f, "inline:w1", "p0", glm::vec2(0.0f, 0.0f) },
            { 1.0f, "inline:w2", "p1", glm::vec2(1.0f, 0.0f) },
            { 2.0f, "inline:w1", "p2", glm::vec2(0.0f, 1.0f) }
        };
        def.States = { st };

        const uint64_t hashBefore = def.ComputeSemanticHash();
        auto defLayoutEdited = def;
        defLayoutEdited.States[0].GraphPosition = glm::vec2(450.0f, -120.0f);
        defLayoutEdited.LayoutRevision += 1;
        ANIMATION_CHECK(hashBefore == defLayoutEdited.ComputeSemanticHash(),
                        "Layout-only GraphPosition and LayoutRevision edits preserve compiled SemanticRevision");

        AnimationResourceCache::Get().Clear();
        std::string diag;
        auto sm1 = AnimationAssetCodec::CompileStateMachineFromDefinition(def, rig, "virtual/flyctrl.axleasset", &diag, &clips);
        auto sm2 = AnimationAssetCodec::CompileStateMachineFromDefinition(defLayoutEdited, rig, "virtual/flyctrl.axleasset", &diag, &clips);
        ANIMATION_CHECK(sm1 && sm2 && sm1->GetCompiledProgram() != nullptr &&
                        sm1->GetCompiledProgram().get() == sm2->GetCompiledProgram().get(),
                        "AnimationResourceCache shares immutable CompiledControllerProgram across layout-only edits");

        Animator animA(rig);
        animA.SetStateMachine(sm1);
        auto animB = animA.Clone(&diag);
        ANIMATION_CHECK(animB && animA.GetSkeleton().get() == animB->GetSkeleton().get() &&
                        animA.GetCompiledProgram().get() == animB->GetCompiledProgram().get(),
                        "Animator::Clone shares immutable Skeleton and CompiledControllerProgram pointers");

        // Measure actual steady-state heap allocations during 120 Update(fixedDt) ticks!
        animA.Update(1.0f / 60.0f); // Warm up
        g_SteadyAllocCount.store(0, std::memory_order_relaxed);
        g_TrackSteadyAllocs.store(true, std::memory_order_release);
        for (int frame = 0; frame < 120; ++frame) {
            animA.Update(1.0f / 60.0f);
        }
        g_TrackSteadyAllocs.store(false, std::memory_order_release);
        const size_t steadyAllocs = g_SteadyAllocCount.load(std::memory_order_relaxed);
        ANIMATION_CHECK(steadyAllocs == 0, "Zero steady-state heap allocations across 120 ticks of 2D BlendSpace + SyncMarkers");
        return true;
    }

    bool TestGameplayEventTraversalArbitrationAndOverflow() {
        using namespace Axle;
        auto rig = BuildBatch3TestRig();

        AnimationClipDefinition evClip;
        evClip.Id = "evc"; evClip.Name = "EvClip"; evClip.Duration = 1.0f;
        evClip.Channels = { MakeLinearBoneClip("EvClip", 1.0f, "Spine", glm::vec3(0, 1, 0), glm::vec3(0, 1, 0))->GetChannels()[0] };
        evClip.Events = {
            { "e0", "OnStart", 0.0f },
            { "e1", "OnMid", 0.5f },
            { "e2", "OnEnd", 1.0f }
        };

        AnimationClipDefinition evClipB = evClip;
        evClipB.Id = "evcb"; evClipB.Name = "EvClipB";
        evClipB.Events = { { "eb", "Secondary", 0.5f } };

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "ev-ctrl"; ctrl.Name = "EvCtrl"; ctrl.EntryStateId = "s-blend";
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
            { "inline:a", BuildCoreTestClip(evClip, rig.get()) },
            { "inline:b", BuildCoreTestClip(evClipB, rig.get()) }
        };
        ctrl.Parameters = { { "px", "Blend", AnimatorParameterType::Float, 0.25f } };
        StateDefinition bsState;
        bsState.Id = "s-blend"; bsState.Name = "Blend"; bsState.NodeType = AnimationNodeType::BlendSpace1D;
        bsState.BlendParameterX = "px"; bsState.Loop = true;
        bsState.BlendPoints = { { 0.0f, "inline:a" }, { 1.0f, "inline:b" } };
        ctrl.States = { bsState };

        auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", nullptr, &clips);
        ANIMATION_CHECK(sm != nullptr, "Compiled event arbitration controller");

        // Zero dt & scrub produce ZERO events
        sm->Update(0.0f, *rig);
        ANIMATION_CHECK(sm->GetCommittedEvents().empty(), "Zero-dt update produces no gameplay events");
        AnimationPose scrubPose;
        ANIMATION_CHECK(sm->SampleStateAtTime("Blend", 0.5f, scrubPose) && sm->GetCommittedEvents().empty(),
                        "Side-effect-free SampleStateAtTime leaves event queue empty");

        // Step across loop seam [0.8 -> 1.2]: at Blend=0.25 clip A dominates (0.75 vs 0.25) -> Secondary suppressed!
        sm->Update(0.6f, *rig); // Fires OnStart(0) and OnMid(0.5)
        ANIMATION_CHECK(sm->GetCommittedEvents().size() == 2 &&
                        sm->GetCommittedEvents()[0].EventName == "OnStart" &&
                        sm->GetCommittedEvents()[1].EventName == "OnMid",
                        "First tick emits Start and Mid from dominant blend clip only");

        sm->Update(0.6f, *rig); // 0.6 -> 1.2 crosses seam: OnEnd(1.0) BEFORE OnStart(0.0 of loop 1)!
        const auto& seamEv = sm->GetCommittedEvents();
        ANIMATION_CHECK(seamEv.size() == 2 && seamEv[0].EventName == "OnEnd" && seamEv[0].LoopIndex == 0 &&
                        seamEv[1].EventName == "OnStart" && seamEv[1].LoopIndex == 1,
                        "Loop seam dispatches outgoing terminal marker before incoming t=0 marker");

        // Overflow bound test: 80 events in 1 tick capped cleanly at MaxQueuedEventsPerTick (64)
        AnimationClipDefinition floodClip;
        floodClip.Id = "flood"; floodClip.Name = "Flood"; floodClip.Duration = 1.0f;
        floodClip.Channels = evClip.Channels;
        for (int i = 0; i < 80; ++i) {
            floodClip.Events.push_back({ "ef-" + std::to_string(i), "Tick", 0.01f * static_cast<float>(i + 1) });
        }
        AnimatorControllerDefinition floodCtrl;
        floodCtrl.Id = "flood-c"; floodCtrl.Name = "FloodCtrl"; floodCtrl.EntryStateId = "s-f";
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> floodClips{
            { "inline:flood", BuildCoreTestClip(floodClip, rig.get()) }
        };
        floodCtrl.States = { { "s-f", "Flood", AnimationNodeType::Clip, "inline:flood", 1.0f, false } };
        auto smFlood = AnimationAssetCodec::CompileStateMachineFromDefinition(floodCtrl, rig, "", nullptr, &floodClips);
        ANIMATION_CHECK(smFlood != nullptr, "Compiled flood test controller");
        smFlood->Update(0.95f, *rig);
        ANIMATION_CHECK(smFlood->DidEventsOverflow() &&
                        smFlood->GetCommittedEvents().size() == AnimatorInstanceState::MaxQueuedEventsPerTick,
                        "Event buffer bounds queue on overflow cleanly without crashing");
        return true;
    }

    bool TestTwoBoneFootIKAndBoundedPelvisSolver() {
        using namespace Axle;

        auto makeBipedSkeleton = []() {
            auto skel = std::make_shared<Skeleton>("FootIKBiped");
            auto addBone = [&](const char* name, int parent, const glm::vec3& pos) {
                Bone b;
                b.Name = name;
                b.ParentID = parent;
                b.HasExplicitBindTRS = true;
                b.BindTranslation = pos;
                b.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                b.BindScale = glm::vec3(1.0f);
                b.LocalTransform = glm::translate(glm::mat4(1.0f), pos);
                return skel->AddBone(b);
            };
            const int pelvis = addBone("Pelvis", -1, glm::vec3(0.0f, 1.0f, 0.0f));
            const int thighL = addBone("ThighL", pelvis, glm::vec3(-0.2f, 0.0f, 0.0f));
            const int calfL  = addBone("CalfL",  thighL, glm::vec3(0.0f, -0.45f, 0.0f));
            addBone("FootL", calfL, glm::vec3(0.0f, -0.45f, 0.0f));
            const int thighR = addBone("ThighR", pelvis, glm::vec3(0.2f, 0.0f, 0.0f));
            const int calfR  = addBone("CalfR",  thighR, glm::vec3(0.0f, -0.45f, 0.0f));
            addBone("FootR", calfR, glm::vec3(0.0f, -0.45f, 0.0f));
            skel->ComputeInverseBindMatrices();
            return skel;
        };

        auto skel = makeBipedSkeleton();
        std::vector<size_t> evalOrder;
        ANIMATION_CHECK(skel->BuildEvaluationOrder(evalOrder), "Build FootIK biped evaluation order");

        FootIKConfig cfg;
        cfg.Enabled = true;
        cfg.PelvisBoneName = "Pelvis";
        cfg.MaxPelvisStepDown = 0.4f;
        cfg.MaxPelvisStepUp = 0.1f;
        cfg.PelvisSmoothSpeed = 200.0f;
        cfg.FootSmoothSpeed = 200.0f;
        cfg.MaxReachRatio = 0.995f;

        TwoBoneIKChainConfig leftChain;
        leftChain.Id = "foot_l"; leftChain.Label = "LeftFoot";
        leftChain.HipBoneName = "ThighL"; leftChain.KneeBoneName = "CalfL"; leftChain.AnkleBoneName = "FootL";
        leftChain.PoleOffsetLocal = glm::vec3(0.0f, 0.0f, 1.0f);
        leftChain.FootSoleHeight = 0.1f;
        leftChain.MaxSlopeRadians = glm::radians(50.0f);

        TwoBoneIKChainConfig rightChain = leftChain;
        rightChain.Id = "foot_r"; rightChain.Label = "RightFoot";
        rightChain.HipBoneName = "ThighR"; rightChain.KneeBoneName = "CalfR"; rightChain.AnkleBoneName = "FootR";
        cfg.Feet = { leftChain, rightChain };

        struct MockGroundState {
            bool HasLeft = true, HasRight = true;
            float LeftY = 0.0f, RightY = 0.0f;
            glm::vec3 LeftNormal{ 0.0f, 1.0f, 0.0f };
            glm::vec3 RightNormal{ 0.0f, 1.0f, 0.0f };
        } ground;

        AnimationIKSolver::ContactTraceFn traceFn = [&](const TwoBoneIKChainConfig& chain,
                                                        const glm::vec3&,
                                                        const glm::vec3&,
                                                        float,
                                                        FootContactSample& outSample) -> bool {
            const bool isLeft = (chain.Id == "foot_l");
            const bool hasHit = isLeft ? ground.HasLeft : ground.HasRight;
            if (!hasHit) return false;
            outSample.HasHit = true;
            outSample.ContactWorldPoint = glm::vec3(0.0f, isLeft ? ground.LeftY : ground.RightY, 0.0f);
            outSample.ContactWorldNormal = isLeft ? ground.LeftNormal : ground.RightNormal;
            return true;
        };

        auto resetPoseToBind = [&](AnimationPose& pose) {
            pose.Transforms.resize(skel->GetBoneCount());
            for (size_t i = 0; i < skel->GetBoneCount(); ++i) {
                const auto& b = skel->GetBones()[i];
                pose.Transforms[i].Translation = b.BindTranslation;
                pose.Transforms[i].Rotation = b.BindRotation;
                pose.Transforms[i].Scale = b.BindScale;
            }
        };

        FootIKRuntimeState state;
        AnimationPose pose;
        std::vector<glm::mat4> globals;
        std::string diag;

        // a) Flat ground at Y=0: no pelvis shift, ankles remain near Y=0.1
        resetPoseToBind(pose);
        ANIMATION_CHECK(AnimationIKSolver::SolveFootIK(pose, *skel, evalOrder, glm::mat4(1.0f), traceFn, cfg, 0.0f, state, &diag),
                        "SolveFootIK flat ground succeeds");
        ANIMATION_CHECK(pose.ComputeGlobalMatricesWithOrder(*skel, evalOrder, globals), "Compute globals flat");
        ANIMATION_CHECK(AnimationTests::Near(state.SmoothedPelvisOffsetY, 0.0f, 1e-4f), "Zero pelvis offset on flat ground");
        ANIMATION_CHECK(AnimationTests::Near(globals[3][3].y, 0.1f, 1e-3f) && AnimationTests::Near(globals[6][3].y, 0.1f, 1e-3f),
                        "Both ankles rest at bind height on flat ground");

        // b) Step down: Left = -0.25, Right = 0.0. Right leg must flex forward (+Z knee bend from straight bind pose!)
        ground.LeftY = -0.25f;
        ground.RightY = 0.0f;
        state.ContinuityValid = false; // snap on test step
        resetPoseToBind(pose);
        ANIMATION_CHECK(AnimationIKSolver::SolveFootIK(pose, *skel, evalOrder, glm::mat4(1.0f), traceFn, cfg, 0.0f, state, &diag),
                        "SolveFootIK uneven stair step succeeds");
        ANIMATION_CHECK(pose.ComputeGlobalMatricesWithOrder(*skel, evalOrder, globals), "Compute globals step");
        ANIMATION_CHECK(AnimationTests::Near(state.SmoothedPelvisOffsetY, -0.25f, 1e-3f), "Pelvis drops -0.25m to reach lower step");
        ANIMATION_CHECK(AnimationTests::Near(globals[3][3].y, -0.15f, 5e-3f), "Lowered left ankle meets Y=-0.25 + 0.1 sole height");
        ANIMATION_CHECK(AnimationTests::Near(globals[6][3].y, 0.1f, 5e-3f), "Right ankle stays planted on Y=0 step");
        ANIMATION_CHECK(globals[5][3].z > 0.05f, "Straight-leg singularity uses PoleOffsetLocal (+Z forward knee bend)");

        // c) Excessive drop beyond MaxPelvisStepDown (L = -1.5, R = 0.0): clamped cleanly without NaN
        ground.LeftY = -1.5f;
        state.ContinuityValid = false;
        resetPoseToBind(pose);
        ANIMATION_CHECK(AnimationIKSolver::SolveFootIK(pose, *skel, evalOrder, glm::mat4(1.0f), traceFn, cfg, 0.0f, state, &diag),
                        "SolveFootIK clamps unreachable target cleanly");
        ANIMATION_CHECK(AnimationTests::Near(state.SmoothedPelvisOffsetY, -cfg.MaxPelvisStepDown, 1e-4f),
                        "Pelvis drop strictly clamped by MaxPelvisStepDown");
        ANIMATION_CHECK(pose.ComputeGlobalMatricesWithOrder(*skel, evalOrder, globals), "Compute globals clamped");
        const float leftLimbReach = glm::length(glm::vec3(globals[3][3]) - glm::vec3(globals[1][3]));
        ANIMATION_CHECK(std::isfinite(leftLimbReach) && leftLimbReach <= 0.90f * cfg.MaxReachRatio + 1e-3f,
                        "Unreachable foot target clamped within MaxReachRatio limb length");

        // d) Steep non-walkable slope (~75 deg) rejected cleanly
        ground.LeftY = 0.0f;
        ground.RightY = -0.2f;
        ground.RightNormal = glm::normalize(glm::vec3(std::sin(glm::radians(75.0f)), std::cos(glm::radians(75.0f)), 0.0f));
        state.ContinuityValid = false;
        resetPoseToBind(pose);
        ANIMATION_CHECK(AnimationIKSolver::SolveFootIK(pose, *skel, evalOrder, glm::mat4(1.0f), traceFn, cfg, 0.0f, state, &diag),
                        "SolveFootIK ignores non-walkable steep contact");
        ANIMATION_CHECK(state.LastContacts[1].HasHit && !state.LastContacts[1].Walkable,
                        "Steep 75-degree slope flagged as non-walkable");

        // e) Airborne miss smooths offsets back toward zero without spikes
        ground.HasLeft = false;
        ground.HasRight = false;
        ground.RightNormal = glm::vec3(0.0f, 1.0f, 0.0f);
        state.SmoothedPelvisOffsetY = -0.3f;
        state.ContinuityValid = true;
        resetPoseToBind(pose);
        ANIMATION_CHECK(AnimationIKSolver::SolveFootIK(pose, *skel, evalOrder, glm::mat4(1.0f), traceFn, cfg, 1.0f / 60.0f, state, &diag),
                        "SolveFootIK airborne transition succeeds");
        ANIMATION_CHECK(state.SmoothedPelvisOffsetY > -0.3f && state.SmoothedPelvisOffsetY < 0.0f,
                        "Airborne miss smoothly relaxes pelvis offset toward zero");

        // f) Invalid hierarchy diagnostic returns false and leaves input pose untouched
        FootIKConfig badCfg = cfg;
        badCfg.Feet = { leftChain };
        badCfg.Feet[0].HipBoneName = "Pelvis";
        badCfg.Feet[0].KneeBoneName = "Pelvis"; // invalid self/non-ancestor knee
        badCfg.Feet[0].AnkleBoneName = "FootL";
        FootIKRuntimeState badState;
        AnimationPose untouchedPose;
        resetPoseToBind(untouchedPose);
        ANIMATION_CHECK(!AnimationIKSolver::SolveFootIK(untouchedPose, *skel, evalOrder, glm::mat4(1.0f), traceFn, badCfg, 1.0f / 60.0f, badState, &diag),
                        "Invalid IK hierarchy fails safely");
        ANIMATION_CHECK(!diag.empty(), "Invalid IK hierarchy reports diagnostic");
        ANIMATION_CHECK(AnimationTests::Near(untouchedPose.Transforms[3].Translation, skel->GetBones()[3].BindTranslation),
                        "Failed IK solve preserves original input pose");

        // g) Steady-state zero-allocation check (warm up 1 tick then measure 60 ticks)
        ground.HasLeft = true; ground.HasRight = true;
        ground.LeftY = -0.15f; ground.RightY = 0.0f;
        resetPoseToBind(pose);
        AnimationIKSolver::SolveFootIK(pose, *skel, evalOrder, glm::mat4(1.0f), traceFn, cfg, 1.0f / 60.0f, state, &diag);
        g_SteadyAllocCount.store(0, std::memory_order_relaxed);
        g_TrackSteadyAllocs.store(true, std::memory_order_release);
        for (int tick = 0; tick < 60; ++tick) {
            resetPoseToBind(pose);
            AnimationIKSolver::SolveFootIK(pose, *skel, evalOrder, glm::mat4(1.0f), traceFn, cfg, 1.0f / 60.0f, state, &diag);
        }
        g_TrackSteadyAllocs.store(false, std::memory_order_release);
        ANIMATION_CHECK(g_SteadyAllocCount.load(std::memory_order_relaxed) == 0,
                        "Zero steady-state heap allocations during Foot IK solving");

        return true;
    }

    bool TestOfflineCrossRigRetargetingMathAndValidation() {
        using namespace Axle;

        auto makeBone = [](int id, const char* name, int parent, const glm::vec3& pos, const glm::quat& rot) {
            Bone b;
            b.ID = id;
            b.Name = name;
            b.ParentID = parent;
            b.HasExplicitBindTRS = true;
            b.BindTranslation = pos;
            b.BindRotation = glm::normalize(rot);
            b.BindScale = glm::vec3(1.0f);
            b.LocalTransform = glm::translate(glm::mat4(1.0f), pos) * glm::mat4_cast(b.BindRotation);
            return b;
        };

        // Source Rig: T-pose arm (+X limb alignment), Pelvis height = 1.0
        SkeletonDefinition srcRig;
        srcRig.Id = "skel-src"; srcRig.Name = "SourceT";
        srcRig.Bones = {
            makeBone(0, "Root",     -1, glm::vec3(0.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)),
            makeBone(1, "Pelvis",    0, glm::vec3(0.0f, 1.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)),
            makeBone(2, "Spine",     1, glm::vec3(0.0f, 0.5f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)),
            makeBone(3, "SrcArmL",   2, glm::vec3(-0.2f, 0.4f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)),
            makeBone(4, "SrcForeL",  3, glm::vec3(-0.4f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
        };
        srcRig.CompatibilitySignature = SkeletonDefinition::ComputeSignature(srcRig.Bones);

        // Target Rig: different proportions (1.6x height), different rest pose (+10 deg Spine, -30 deg Arm),
        // different local joint axes (-Y forearm), plus unmapped child WristProp
        SkeletonDefinition tgtRig;
        tgtRig.Id = "skel-tgt"; tgtRig.Name = "TargetA";
        const glm::quat spineRefLocalRot = glm::angleAxis(glm::radians(10.0f), glm::vec3(0.0f, 0.0f, 1.0f));
        const glm::quat armRefLocalRot = glm::angleAxis(glm::radians(-30.0f), glm::vec3(0.0f, 0.0f, 1.0f));
        tgtRig.Bones = {
            makeBone(0, "TgtRoot",   -1, glm::vec3(0.0f, 0.0f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)),
            makeBone(1, "TgtPelvis",  0, glm::vec3(0.0f, 1.6f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)),
            makeBone(2, "TgtSpine",   1, glm::vec3(0.0f, 0.8f, 0.0f), spineRefLocalRot),
            makeBone(3, "TgtArmL",    2, glm::vec3(-0.35f, 0.6f, 0.0f), armRefLocalRot),
            makeBone(4, "TgtForeL",   3, glm::vec3(0.0f, -0.65f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)),
            makeBone(5, "WristProp",  4, glm::vec3(0.0f, -0.35f, 0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
        };
        tgtRig.CompatibilitySignature = SkeletonDefinition::ComputeSignature(tgtRig.Bones);

        // Build Retarget Profile with +90 deg Y basis transform B: Source +Z -> Target +X
        AnimationRetargetProfileDefinition profile;
        profile.Id = "prof-b5";
        profile.Name = "SrcToTarget";
        profile.SourceSkeletonRef = "Source.axleasset";
        profile.SourceRigSignature = srcRig.CompatibilitySignature;
        profile.TargetSkeletonRef = "Target.axleasset";
        profile.TargetRigSignature = tgtRig.CompatibilitySignature;
        profile.SourceRootBoneName = "Root";
        profile.TargetRootBoneName = "TgtRoot";
        profile.SourceToTargetBasisRotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        profile.TransformStrictness = RetargetTransformStrictness::PreserveTargetOffsets;
        profile.RootTranslationPolicy = RetargetRootTranslationPolicy::TransferProportional;
        profile.RootTranslationScale = 1.0f;
        profile.SampleRate = 30;
        profile.JointMappings = {
            { "m0", "Root",     "", "TgtRoot",   "", RetargetChainRole::Root,    true },
            { "m1", "Pelvis",   "", "TgtPelvis", "", RetargetChainRole::Spine,   true },
            { "m2", "Spine",    "", "TgtSpine",  "", RetargetChainRole::Spine,   true },
            { "m3", "SrcArmL",  "", "TgtArmL",   "", RetargetChainRole::ArmLeft, true },
            { "m4", "SrcForeL", "", "TgtForeL",  "", RetargetChainRole::ArmLeft, true }
        };

        // Source Clip: SrcArmL bends +45 deg around Z, Root travels +2m along Source +Z, Event & SyncMarker
        AnimationClipDefinition srcClip;
        srcClip.Id = "clip-src"; srcClip.Name = "Slash"; srcClip.Duration = 1.0f; srcClip.FrameRate = 30.0f;
        srcClip.SkeletonRef = "Source.axleasset";
        srcClip.CompatibilitySignature = srcRig.CompatibilitySignature;
        srcClip.RootMotion.Mode = RootMotionMode::RootBone;
        srcClip.RootMotion.ExtractTranslationZ = true;
        srcClip.SyncMarkers = { { "sm1", "Peak", 0.5f } };
        srcClip.Events = { { "ev1", "Swing", 0.5f, "bone:SrcForeL", 1.5f, 9, "SrcArmL" } };
        {
            AnimationChannel chRoot;
            chRoot.BoneName = "Root";
            chRoot.Positions = { { 0.0f, glm::vec3(0.0f) }, { 1.0f, glm::vec3(0.0f, 0.0f, 2.0f) } };
            srcClip.Channels.push_back(chRoot);

            AnimationChannel chArm;
            chArm.BoneName = "SrcArmL";
            chArm.Rotations = {
                { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
                { 1.0f, glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f)) }
            };
            srcClip.Channels.push_back(chArm);
        }

        RetargetBakeOptions bakeOpts;
        bakeOpts.OutputClipName = "TargetSlash";
        bakeOpts.SourceClipRef = "Slash.axleasset";
        bakeOpts.SourceSkeletonRef = "Source.axleasset";
        bakeOpts.TargetSkeletonRef = "Target.axleasset";
        bakeOpts.RetargetProfileRef = "Profile.axleasset";

        const RetargetBakeResult res = AnimationRetargeter::BakeClip(srcClip, srcRig, tgtRig, profile, bakeOpts);
        ANIMATION_CHECK(res.Success && res.Errors.empty(), "Offline retarget bake succeeds across differing rigs and basis");

        // Verify deterministic repeat produces identical output
        const RetargetBakeResult res2 = AnimationRetargeter::BakeClip(srcClip, srcRig, tgtRig, profile, bakeOpts);
        ANIMATION_CHECK(res2.Success && res.TargetClip.Channels == res2.TargetClip.Channels &&
                        res.TargetClip.Events == res2.TargetClip.Events &&
                        res.TargetClip.SyncMarkers == res2.TargetClip.SyncMarkers,
                        "Offline retarget bake is deterministic");

        // Sample baked clip at t=1.0 on TargetSkeleton and verify exact math Rt(t) = B * D * inv(B) * RtRef
        const auto tgtSkel = BuildAnimationSkeleton(tgtRig);
        ANIMATION_CHECK(tgtSkel != nullptr, "Build TargetSkeleton");
        AnimationClip runtimeBaked(res.TargetClip.Name, res.TargetClip.Duration, res.TargetClip.FrameRate);
        for (const auto& ch : res.TargetClip.Channels) runtimeBaked.AddChannel(ch);

        AnimationPose bakedPose;
        runtimeBaked.SamplePose(1.0f, *tgtSkel, bakedPose, false);
        std::vector<glm::mat4> globals;
        bakedPose.ComputeGlobalMatrices(*tgtSkel, globals);

        // Expected Root translation: +2.0 *Z in source rotated +90Y -> +2.0 *X, scaled by Pelvis ratio (1.6 / 1.0) -> +3.2 X!
        ANIMATION_CHECK(AnimationTests::Near(glm::vec3(globals[0][3]), glm::vec3(3.2f, 0.0f, 0.0f), 1e-3f),
                        "TransferProportional scales root travel in rotated target character basis (3.2m along +X)");

        // Unmapped WristProp preserves exact target bind offset (-0.35 Y relative to ForeL) and ForeL keeps (-0.65 Y)
        ANIMATION_CHECK(AnimationTests::Near(bakedPose.Transforms[4].Translation, glm::vec3(0.0f, -0.65f, 0.0f), 1e-4f) &&
                        AnimationTests::Near(bakedPose.Transforms[5].Translation, glm::vec3(0.0f, -0.35f, 0.0f), 1e-4f),
                        "Target bone lengths and unmapped child local offsets are preserved");

        // Exact global orientation equation check on TgtArmL (index 3):
        // D = rotZ(+45), B = rotY(+90) => B * D * inv(B) = rotX(+45). RtRef[TgtArmL] = spineRef(10Z) * armRef(-30Z) = -20Z.
        const glm::quat expectedDeltaTarget = glm::angleAxis(glm::radians(45.0f), glm::vec3(1.0f, 0.0f, 0.0f));
        const glm::quat rtRefArm = glm::normalize(spineRefLocalRot * armRefLocalRot);
        const glm::quat expectedRtArm = glm::normalize(expectedDeltaTarget * rtRefArm);
        const glm::quat actualRtArm = glm::normalize(glm::quat_cast(glm::mat3(globals[3])));
        ANIMATION_CHECK(std::abs(glm::dot(actualRtArm, expectedRtArm)) > 0.9999f,
                        "Target global orientation matches analytic B * D * inv(B) * RtRef");

        // Event & SyncMarker remapping check
        ANIMATION_CHECK(res.TargetClip.SyncMarkers.size() == 1 && res.TargetClip.SyncMarkers[0].Name == "Peak",
                        "Baked clip preserves SyncMarkers");
        ANIMATION_CHECK(res.TargetClip.Events.size() == 1 &&
                        res.TargetClip.Events[0].JointRef == "TgtArmL" &&
                        res.TargetClip.Events[0].StringParam == "bone:TgtForeL",
                        "Baked clip preserves markers and remaps declared JointRef payloads");

        // InPlace policy removes planar XZ root displacement & yaw while setting RootMotion None
        auto inPlaceProfile = profile;
        inPlaceProfile.RootTranslationPolicy = RetargetRootTranslationPolicy::InPlace;
        auto inPlaceSrc = srcClip;
        {
            AnimationChannel chRoot;
            chRoot.BoneName = "Root";
            chRoot.Positions = { { 0.0f, glm::vec3(0.0f) }, { 1.0f, glm::vec3(1.0f, 0.25f, 2.0f) } };
            chRoot.Rotations = { { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) }, { 1.0f, glm::angleAxis(glm::radians(60.0f), glm::vec3(0, 1, 0)) } };
            inPlaceSrc.Channels[0] = chRoot;
        }
        const RetargetBakeResult inPlaceRes = AnimationRetargeter::BakeClip(inPlaceSrc, srcRig, tgtRig, inPlaceProfile, bakeOpts);
        ANIMATION_CHECK(inPlaceRes.Success && inPlaceRes.TargetClip.RootMotion.Mode == RootMotionMode::None,
                        "InPlace policy succeeds and clears RootMotion extraction");
        AnimationClip inPlaceRuntime("InPlace", inPlaceRes.TargetClip.Duration, inPlaceRes.TargetClip.FrameRate);
        for (const auto& ch : inPlaceRes.TargetClip.Channels) inPlaceRuntime.AddChannel(ch);
        inPlaceRuntime.SamplePose(1.0f, *tgtSkel, bakedPose, false);
        ANIMATION_CHECK(AnimationTests::Near(bakedPose.Transforms[0].Translation.x, 0.0f, 1e-4f) &&
                        AnimationTests::Near(bakedPose.Transforms[0].Translation.z, 0.0f, 1e-4f) &&
                        AnimationTests::Near(bakedPose.Transforms[0].Translation.y, 0.4f, 1e-3f) &&
                        AnimationTests::Near(bakedPose.Transforms[0].Rotation.y, 0.0f, 1e-3f),
                        "InPlace policy strips root planar XZ translation and root yaw heading");

        // STEP key preservation check
        auto stepClip = srcClip;
        stepClip.Channels[1].RotationsInterpolation = AnimationInterpolation::Step;
        stepClip.Channels[1].Rotations = {
            { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
            { 0.5f, glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f)) },
            { 1.0f, glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f)) }
        };
        const RetargetBakeResult stepRes = AnimationRetargeter::BakeClip(stepClip, srcRig, tgtRig, profile, bakeOpts);
        ANIMATION_CHECK(stepRes.Success, "STEP key clip bakes cleanly");
        AnimationClip stepRuntime("Step", stepRes.TargetClip.Duration, stepRes.TargetClip.FrameRate);
        for (const auto& ch : stepRes.TargetClip.Channels) stepRuntime.AddChannel(ch);
        stepRuntime.SamplePose(0.45f, *tgtSkel, bakedPose, false);
        bakedPose.ComputeGlobalMatrices(*tgtSkel, globals);
        const glm::quat preStepRot = glm::normalize(glm::quat_cast(glm::mat3(globals[3])));
        ANIMATION_CHECK(std::abs(glm::dot(preStepRot, rtRefArm)) > 0.9999f,
                        "STEP track holds pre-step pose strictly before keyframe boundary");

        // Non-root animated translation rules: StrictRotationOnly rejects vs PreserveTargetOffsets diagnoses & preserves offsets
        auto transClip = srcClip;
        AnimationChannel chSpine;
        chSpine.BoneName = "Spine";
        chSpine.Positions = { { 0.0f, glm::vec3(0.0f, 0.5f, 0.0f) }, { 1.0f, glm::vec3(0.0f, 1.2f, 0.0f) } };
        transClip.Channels.push_back(chSpine);
        auto strictProfile = profile;
        strictProfile.TransformStrictness = RetargetTransformStrictness::StrictRotationOnly;
        ANIMATION_CHECK(!AnimationRetargeter::BakeClip(transClip, srcRig, tgtRig, strictProfile, bakeOpts).Success,
                        "StrictRotationOnly rejects animated non-root local translation on mapped chain");
        const RetargetBakeResult preserveRes = AnimationRetargeter::BakeClip(transClip, srcRig, tgtRig, profile, bakeOpts);
        ANIMATION_CHECK(preserveRes.Success && !preserveRes.Diagnostics.empty(),
                        "PreserveTargetOffsets succeeds while emitting non-root translation diagnostic");

        // Reject animated non-uniform / negative / zero scale
        auto badScaleClip = srcClip;
        AnimationChannel chBadScale = srcClip.Channels[1];
        chBadScale.Scales = { { 0.0f, glm::vec3(1.0f) }, { 1.0f, glm::vec3(1.0f, 2.0f, 1.0f) } };
        badScaleClip.Channels[1] = chBadScale;
        ANIMATION_CHECK(!AnimationRetargeter::BakeClip(badScaleClip, srcRig, tgtRig, profile, bakeOpts).Success,
                        "Non-uniform animated scale on mapped joint is rejected");
        badScaleClip.Channels[1].Scales[1].Value = glm::vec3(-1.0f, -1.0f, -1.0f);
        ANIMATION_CHECK(!AnimationRetargeter::BakeClip(badScaleClip, srcRig, tgtRig, profile, bakeOpts).Success,
                        "Negative scale on mapped joint is rejected");

        // Validation rejections: rig mismatch, duplicate target bone, topology inversion, unmapped event joint
        auto badSigProf = profile;
        badSigProf.SourceRigSignature = "stale-sig";
        ANIMATION_CHECK(!AnimationRetargeter::ValidateProfileForRigs(badSigProf, srcRig, tgtRig).Valid,
                        "Profile rig signature mismatch rejected");

        auto dupTgtProf = profile;
        dupTgtProf.JointMappings[4].TargetBoneName = "TgtArmL";
        ANIMATION_CHECK(!dupTgtProf.Validate(), "Duplicate target joint mapping rejected");

        auto invertTopoProf = profile;
        invertTopoProf.JointMappings[3] = { "m3", "SrcArmL", "", "TgtForeL", "", RetargetChainRole::ArmLeft, true };
        invertTopoProf.JointMappings[4] = { "m4", "SrcForeL", "", "TgtArmL", "", RetargetChainRole::ArmLeft, true };
        ANIMATION_CHECK(!AnimationRetargeter::ValidateProfileForRigs(invertTopoProf, srcRig, tgtRig).Valid,
                        "Inverted ancestor topology between source and target rejected");

        auto unmappedEvClip = srcClip;
        unmappedEvClip.Events[0].JointRef = "UnmappedHand";
        ANIMATION_CHECK(!AnimationRetargeter::BakeClip(unmappedEvClip, srcRig, tgtRig, profile, bakeOpts).Success,
                        "Event referencing unmapped source joint fails cleanly");

        return true;
    }

    bool TestJoint1024LimitTopologicalAndPoseMatrices() {
        using namespace Axle;

        auto makeChainDef = [](size_t jointCount) {
            SkeletonDefinition def;
            def.Id = "chain-" + std::to_string(jointCount);
            def.Name = def.Id;
            def.Bones.resize(jointCount);
            for (size_t i = 0; i < jointCount; ++i) {
                Bone b;
                b.ID = static_cast<int>(i);
                b.Name = "B_" + std::to_string(i);
                b.ParentID = i == 0 ? -1 : static_cast<int>(i - 1);
                b.HasExplicitBindTRS = true;
                b.BindTranslation = glm::vec3(0.1f, 0.0f, 0.0f);
                b.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                b.BindScale = glm::vec3(1.0f);
                b.LocalTransform = glm::translate(glm::mat4(1.0f), b.BindTranslation);
                b.InverseBindMatrix = glm::translate(glm::mat4(1.0f), -glm::vec3(0.1f * static_cast<float>(i + 1), 0.0f, 0.0f));
                def.Bones[i] = std::move(b);
            }
            def.CompatibilitySignature = SkeletonDefinition::ComputeSignature(def.Bones);
            return def;
        };

        std::string diag;
        // 256-joint and 1024-joint skeletons build, validate & compile
        for (size_t n : { size_t(256), size_t(1024) }) {
            auto def = makeChainDef(n);
            auto skel = BuildAnimationSkeleton(def, &diag);
            ANIMATION_CHECK(skel && skel->GetBoneCount() == n && skel->IsTopologicallyOrdered(),
                            "Skeleton <= 1024 joints builds and is topologically ordered");

            AnimationPose pose;
            ANIMATION_CHECK(pose.InitFromSkeletonBindPose(*skel), "Bind pose init on <= 1024 joints");
            pose.Transforms[0].Translation += glm::vec3(0.0f, 2.0f, 0.0f);

            std::vector<glm::mat4> linearGlobals, refGlobals, refSkin;
            std::vector<PackedBoneMatrix3x4> packedSkin;
            ANIMATION_CHECK(pose.ComputeLinearGlobalMatrices(*skel, static_cast<uint32_t>(n), linearGlobals),
                            "ComputeLinearGlobalMatrices succeeds");
            ANIMATION_CHECK(pose.ComputeGlobalMatrices(*skel, refGlobals) &&
                            pose.ComputeSkinningMatrices(*skel, refSkin) &&
                            pose.ComputePackedSkinningMatrices(*skel, static_cast<uint32_t>(n), linearGlobals, packedSkin),
                            "ComputePackedSkinningMatrices succeeds");
            ANIMATION_CHECK(packedSkin.size() == n && sizeof(PackedBoneMatrix3x4) == 48,
                            "PackedBoneMatrix3x4 is 48 bytes and matches bone count");
            for (size_t i = 0; i < n; i += (n / 8)) {
                const glm::mat4& m = refSkin[i];
                ANIMATION_CHECK(AnimationTests::Near(packedSkin[i].Row0.x, m[0][0]) &&
                                AnimationTests::Near(packedSkin[i].Row0.w, m[3][0]) &&
                                AnimationTests::Near(packedSkin[i].Row1.w, m[3][1]) &&
                                AnimationTests::Near(packedSkin[i].Row2.w, m[3][2]),
                                "PackedBoneMatrix3x4 rows match mat4 columns");
            }

            if (n == 256) {
                AnimatorControllerDefinition ctrl;
                ctrl.Id = "ctrl-256"; ctrl.Name = "Ctrl256"; ctrl.EntryStateId = "s-idle";
                ctrl.CompatibilitySignature = def.CompatibilitySignature;
                ctrl.States = { { "s-idle", "Idle", AnimationNodeType::Clip, "c256", 1.0f, true } };
                auto clip = std::make_shared<AnimationClip>("Idle256", 1.0f);
                std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{ { "c256", clip } };
                auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, skel, "", &diag, &clips);
                ANIMATION_CHECK(sm != nullptr, "Compiled controller on 256-joint rig succeeds");
            }
        }

        // 1025-joint rig must reject across Skeleton, SkeletalMeshData, and CompiledControllerProgram
        {
            auto overDef = makeChainDef(1025);
            ANIMATION_CHECK(!BuildAnimationSkeleton(overDef, &diag) && !diag.empty(),
                            "BuildAnimationSkeleton rejects 1025-joint rig");
            auto overRig = std::make_shared<Skeleton>("Over1025");
            for (const auto& b : overDef.Bones) overRig->AddBone(b);
            ANIMATION_CHECK(overRig->RebuildDerivedData(), "Raw 1025-joint rig valid as raw graph but over runtime limit");

            SkeletalMeshData badMesh;
            badMesh.Name = "OverMesh"; badMesh.SkeletonRef = overRig;
            badMesh.Vertices.resize(3);
            badMesh.Vertices[1].Position.x = 1.0f; badMesh.Vertices[2].Position.y = 1.0f;
            for (auto& v : badMesh.Vertices) v.JointWeights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
            badMesh.Indices = { 0u, 1u, 2u };
            ANIMATION_CHECK(!SkeletalMesh::Create(badMesh, &diag) && !diag.empty(),
                            "SkeletalMesh::Create rejects 1025-joint rig");

            AnimatorControllerDefinition ctrl;
            ctrl.Id = "ctrl-over"; ctrl.Name = "CtrlOver"; ctrl.EntryStateId = "s0";
            ctrl.States = { { "s0", "Idle", AnimationNodeType::Clip, "c0", 1.0f, true } };
            auto clip = std::make_shared<AnimationClip>("Idle", 1.0f);
            std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{ { "c0", clip } };
            ANIMATION_CHECK(!AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, overRig, "", &diag, &clips) && !diag.empty(),
                            "CompiledControllerProgram rejects 1025-joint rig");
        }

        // Reverse child-before-parent chain sorts into parent-before-child + vertex remap + deformed AABB
        {
            Bone leaf; leaf.Name = "Leaf"; leaf.ParentID = 1; leaf.LocalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(1, 0, 0));
            Bone mid; mid.Name = "Mid"; mid.ParentID = 2; mid.LocalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0, 2, 0));
            Bone root; root.Name = "Root"; root.ParentID = -1; root.LocalTransform = glm::mat4(1.0f);
            std::vector<Bone> bones = { leaf, mid, root }; // indices: 0=Leaf, 1=Mid, 2=Root
            Skeleton rawUnsorted("Unsorted");
            for (const auto& b : bones) rawUnsorted.AddBone(b);
            ANIMATION_CHECK(rawUnsorted.RebuildDerivedData() && !rawUnsorted.IsTopologicallyOrdered(),
                            "Child-before-parent rig detected as non-topological");

            std::vector<int> oldToNew;
            ANIMATION_CHECK(Skeleton::SortBonesTopologically(bones, &oldToNew) && oldToNew.size() == 3,
                            "SortBonesTopologically succeeds");
            ANIMATION_CHECK(bones[0].Name == "Root" && bones[1].Name == "Mid" && bones[2].Name == "Leaf",
                            "Topological sort places Root -> Mid -> Leaf");
            ANIMATION_CHECK(oldToNew[2] == 0 && oldToNew[1] == 1 && oldToNew[0] == 2,
                            "oldToNew vertex remapping indices exact");

            auto sortedSkel = std::make_shared<Skeleton>("Sorted");
            for (const auto& b : bones) sortedSkel->AddBone(b);
            ANIMATION_CHECK(sortedSkel->RebuildDerivedData() && sortedSkel->IsTopologicallyOrdered(),
                            "Sorted skeleton IsTopologicallyOrdered == true");

            AnimationPose p; p.InitFromSkeletonBindPose(*sortedSkel);
            p.Transforms[0].Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
            std::vector<glm::mat4> globalsLin, globalsRef;
            ANIMATION_CHECK(p.ComputeLinearGlobalMatrices(*sortedSkel, 3, globalsLin) &&
                            p.ComputeGlobalMatrices(*sortedSkel, globalsRef) &&
                            AnimationTests::Near(globalsLin[2], globalsRef[2]),
                            "Linear FK matches reference topological FK under rotated parent");

            std::vector<JointLocalBounds> jBounds(3);
            jBounds[2] = { glm::vec3(-0.1f, -0.1f, -0.1f), glm::vec3(0.1f, 0.1f, 0.1f), true };
            glm::vec3 dMin, dMax;
            ANIMATION_CHECK(AnimationPose::ComputeDeformedBounds(*sortedSkel, jBounds, globalsLin, dMin, dMax),
                            "ComputeDeformedBounds succeeds");
            // Root rotated +90 deg Z: Mid=(0,2,0)->(-2,0,0), Leaf=(1,0,0)->(-2,1,0)
            ANIMATION_CHECK(AnimationTests::Near(0.5f * (dMin + dMax), glm::vec3(-2.0f, 1.0f, 0.0f), 1e-3f),
                            "Deformed AABB center tracks animated leaf global transform");
        }
        return true;
    }

    bool TestKeyCursorAndFloatCurveValidation() {
        using namespace Axle;

        // Cursor vs Stateless parity across all 4 interpolation modes + backward seeks + wraps
        AnimationChannel ch;
        ch.BoneName = "Root";
        for (AnimationInterpolation mode : { AnimationInterpolation::Step,
                                             AnimationInterpolation::StepNext,
                                             AnimationInterpolation::Linear,
                                             AnimationInterpolation::CubicSpline }) {
            ch.PositionsInterpolation = mode;
            ch.RotationsInterpolation = mode;
            ch.ScalesInterpolation = mode;
            ch.Positions = {
                { 0.0f, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec4(0.0f), glm::vec4(1.0f, 0.5f, 0.0f, 0.0f) },
                { 0.3f, glm::vec3(1.0f, 2.0f, 0.0f), glm::vec4(0.5f, 0.2f, 0.0f, 0.0f), glm::vec4(-0.5f, 1.0f, 0.0f, 0.0f) },
                { 0.7f, glm::vec3(3.0f, 1.0f, 2.0f), glm::vec4(0.0f, 1.0f, 0.5f, 0.0f), glm::vec4(1.0f, 0.0f, 0.5f, 0.0f) },
                { 1.0f, glm::vec3(4.0f, 0.0f, 1.0f), glm::vec4(0.0f), glm::vec4(0.0f) }
            };
            ch.Rotations = {
                { 0.0f, glm::angleAxis(0.0f, glm::vec3(0,1,0)) },
                { 0.4f, glm::angleAxis(0.8f, glm::vec3(0,1,0)) },
                { 1.0f, glm::angleAxis(1.6f, glm::vec3(0,1,0)) }
            };
            ch.Scales = {
                { 0.0f, glm::vec3(1.0f) },
                { 0.5f, glm::vec3(1.5f) },
                { 1.0f, glm::vec3(2.0f) }
            };

            AnimationFloatCurve curve;
            curve.Id = "ik-weight";
            curve.Name = "IKWeight";
            curve.Interpolation = mode;
            curve.Keys = {
                { 0.0f, 0.0f, glm::vec4(0.0f), glm::vec4(1.0f, 0.0f, 0.0f, 0.0f) },
                { 0.35f, 0.8f, glm::vec4(0.5f, 0.0f, 0.0f, 0.0f), glm::vec4(-0.2f, 0.0f, 0.0f, 0.0f) },
                { 0.75f, 0.2f, glm::vec4(0.1f, 0.0f, 0.0f, 0.0f), glm::vec4(0.4f, 0.0f, 0.0f, 0.0f) },
                { 1.0f, 1.0f }
            };

            ChannelKeyCursor chCursor;
            CurveKeyCursor curCursor;
            const BoneTransform bind;
            const float sampleTimes[] = {
                0.0f, 0.05f, 0.15f, 0.3f, 0.35f, 0.52f, 0.7f, 0.88f, 1.0f,
                0.0f, 0.2f, 0.95f, 0.4f, 0.1f, 0.65f, 0.0f, 0.75f, 1.0f
            };
            for (float t : sampleTimes) {
                const auto xfStateless = ch.EvaluateBoneTransform(t, bind);
                const auto xfCursor = ch.EvaluateBoneTransform(t, bind, chCursor);
                ANIMATION_CHECK(xfStateless.Translation == xfCursor.Translation &&
                                xfStateless.Rotation == xfCursor.Rotation &&
                                xfStateless.Scale == xfCursor.Scale,
                                "ChannelKeyCursor bit-exact match with stateless EvaluateBoneTransform");
                const float fStateless = curve.Evaluate(t);
                const float fCursor = curve.Evaluate(t, curCursor);
                ANIMATION_CHECK(fStateless == fCursor, "CurveKeyCursor bit-exact match with stateless Evaluate");
            }
        }

        // AnimationFloatCurve DSL round-trip + negative validation + retarget propagation
        AnimationClipDefinition clipDef;
        clipDef.Id = "curve-clip"; clipDef.Name = "CurveClip"; clipDef.Duration = 1.0f; clipDef.FrameRate = 30.0f;
        AnimationChannel rootCh; rootCh.BoneName = "Root";
        rootCh.Positions = { { 0.0f, glm::vec3(0.0f) }, { 1.0f, glm::vec3(1.0f, 0.0f, 0.0f) } };
        clipDef.Channels = { rootCh };
        AnimationFloatCurve ikL;
        ikL.Id = "curve-ik-l"; ikL.Name = "FootIK_Left"; ikL.Interpolation = AnimationInterpolation::CubicSpline;
        ikL.Keys = {
            { 0.0f, 1.0f, glm::vec4(0.0f), glm::vec4(0.25f, 0.0f, 0.0f, 0.0f) },
            { 1.0f, 0.0f, glm::vec4(-0.5f, 0.0f, 0.0f, 0.0f), glm::vec4(0.0f) }
        };
        clipDef.Curves = { ikL };

        AssetDocument encoded, parsed;
        AnimationClipDefinition decoded;
        std::string err;
        ANIMATION_CHECK(AnimationAssetCodec::EncodeAnimationClip(clipDef, encoded) &&
                        AssetDSL::ParseSource(AssetDSL::SerializeDocument(encoded), parsed) &&
                        AnimationAssetCodec::DecodeAnimationClip(parsed, decoded, &err),
                        "AnimationFloatCurve round-trips through AssetDSL");
        ANIMATION_CHECK(decoded == clipDef && AnimationTests::Near(decoded.Curves[0].Evaluate(0.5f), ikL.Evaluate(0.5f)),
                        "Decoded FloatCurve preserves keys and tangents");

        // Negative validation
        auto dupName = clipDef;
        dupName.Curves.push_back(ikL);
        dupName.Curves[1].Id = "curve-ik-l-2";
        ANIMATION_CHECK(!dupName.Validate(), "Duplicate FloatCurve name rejected");
        auto badKeyRange = clipDef;
        badKeyRange.Curves[0].Keys[1].TimeStamp = 2.0f;
        ANIMATION_CHECK(!badKeyRange.Validate(), "Out-of-range FloatCurve timestamp rejected");
        auto oneCubic = clipDef;
        oneCubic.Curves[0].Keys.pop_back();
        ANIMATION_CHECK(!oneCubic.Validate(), "Single-key CubicSpline FloatCurve rejected");

        // Retarget preserves float curves cleanly
        SkeletonDefinition rigDef;
        rigDef.Id = "r-src"; rigDef.Name = "SrcRig";
        Bone bRoot; bRoot.Name = "Root"; bRoot.ParentID = -1;
        rigDef.Bones = { bRoot };
        rigDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(rigDef.Bones);
        clipDef.CompatibilitySignature = rigDef.CompatibilitySignature;

        AnimationRetargetProfileDefinition prof;
        prof.Id = "prof-1"; prof.Name = "Prof";
        prof.SourceSkeletonRef = "s.axleasset"; prof.TargetSkeletonRef = "t.axleasset";
        prof.SourceRigSignature = rigDef.CompatibilitySignature; prof.TargetRigSignature = rigDef.CompatibilitySignature;
        prof.SourceRootBoneName = "Root"; prof.TargetRootBoneName = "Root";
        prof.JointMappings = { { "m0", "Root", "", "Root", "", RetargetChainRole::Root, true } };
        const auto bakedRes = AnimationRetargeter::BakeClip(clipDef, rigDef, rigDef, prof);
        ANIMATION_CHECK(bakedRes.Success && bakedRes.TargetClip.Curves == clipDef.Curves,
                        "Retarget bake preserves authored AnimationFloatCurve tracks");
        return true;
    }

    bool TestPoseGraphVMInertializationCurvesAndSnapshots() {
        using namespace Axle;

        // 1. Register reuse (RequiredPoseRegisters < VirtualRegisterCount), Zero-Weight & MaxLOD pruning
        {
            auto rig = BuildBatch3TestRig();
            auto clipBase = MakeLinearBoneClip("Base", 1.0f, "Spine", glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(2.0f, 1.0f, 0.0f));
            auto clipL0 = MakeLinearBoneClip("L0", 1.0f, "UpperArm", glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(0.0f, 4.0f, 0.0f));
            auto clipL1 = MakeLinearBoneClip("L1", 1.0f, "UpperArm", glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(0.0f, 2.0f, 3.0f));
            auto clipAct = MakeLinearBoneClip("Act", 0.5f, "UpperArm", glm::vec3(1.0f, 2.0f, 0.0f), glm::vec3(1.0f, 2.0f, 0.0f));

            AnimatorControllerDefinition ctrl;
            ctrl.Id = "vm-ctrl"; ctrl.Name = "VMCtrl"; ctrl.EntryStateId = "s-base";
            ctrl.Parameters = {
                { "p-w0", "W0", AnimatorParameterType::Float, 0.0f },
                { "p-w1", "W1", AnimatorParameterType::Float, 1.0f }
            };
            StateDefinition stBase;
            stBase.Id = "s-base"; stBase.Name = "Base"; stBase.NodeType = AnimationNodeType::Clip;
            stBase.MotionAssetRef = "inline:base";
            StateDefinition stAlt;
            stAlt.Id = "s-alt"; stAlt.Name = "Alt"; stAlt.NodeType = AnimationNodeType::Clip;
            stAlt.MotionAssetRef = "inline:base";
            ctrl.States = { stBase, stAlt };

            TransitionDefinition tr;
            tr.Id = "tr-bs"; tr.FromState = "s-base"; tr.ToState = "s-alt"; tr.CrossfadeSeconds = 0.2f;
            tr.BlendMode = TransitionBlendMode::Inertialize;
            ctrl.Transitions = { tr };

            AnimationLayerDefinition l0{ "l0", "Layer0", AnimationLayerMode::Override, 0.0f, "p-w0", "", "inline:l0", "", 1.0f, true, false, 255 };
            AnimationLayerDefinition l1{ "l1", "Layer1", AnimationLayerMode::Override, 1.0f, "p-w1", "", "inline:l1", "", 1.0f, true, false, 1 };
            ctrl.Layers = { l0, l1 };
            ctrl.Actions = {
                { "a0", "Action0", "inline:act", "l0", "", 5, 0.0f, 0.05f, 1.0f, false }
            };

            std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
                { "inline:base", clipBase },
                { "inline:l0", clipL0 },
                { "inline:l1", clipL1 },
                { "inline:act", clipAct }
            };
            std::string diag;
            auto prog = CompiledPoseProgram::Compile(ctrl, rig, clips, &diag);
            if (!prog) std::cerr << "VM Compile diag: " << diag << "\n";
            ANIMATION_CHECK(prog != nullptr, "CompiledPoseProgram::Compile succeeds on multi-layer controller");
            ANIMATION_CHECK(!prog->Ops.empty() && prog->RequiredPoseRegisters < prog->VirtualRegisterCount,
                            "Backward-liveness register allocator reuses PoseRegisters (Required < Virtual)");

            AnimatorInstanceState inst;
            inst.Initialize(prog);
            PoseEvalScratch scratch;
            const int upperIdx = rig->FindBoneIndex("UpperArm");
            ANIMATION_CHECK(upperIdx >= 0, "UpperArm bone present");

            // Weight(l0)==0 & currentLOD=2 > l1.MaxLOD(1): both layers + actions pruned
            inst.UpdateAndPrune(0.0f, scratch, 2);
            inst.ExecuteActiveOps(scratch, 0);
            ANIMATION_CHECK(scratch.LastPrunedOpCount >= 4 && scratch.LastActiveOpCount >= 2,
                            "Pass A prunes zero-weight layer, MaxLOD-exceeded layer, and inactive actions");
            ANIMATION_CHECK(AnimationTests::Near(inst.GetCurrentPose().Transforms[static_cast<size_t>(upperIdx)].Translation, glm::vec3(0.5f, 0.5f, 0.0f), 1e-3f),
                            "Pruned layers do not alter bind/base UpperArm transform");

            // At currentLOD=1, Layer1 (MaxLOD=1) is active cleanly
            inst.UpdateAndPrune(0.0f, scratch, 1);
            inst.ExecuteActiveOps(scratch, 0);
            ANIMATION_CHECK(AnimationTests::Near(inst.GetCurrentPose().Transforms[static_cast<size_t>(upperIdx)].Translation, glm::vec3(0.0f, 2.0f, 0.0f), 1e-3f),
                            "Unpruned MaxLOD=1 layer evaluates at LOD 1");
        }

        // 2. Quintic C1 Inertialization (Base Transitions, Mid-Inertialization Interrupt, Action FadeMode::Inertialize)
        {
            auto rig = BuildBatch3TestRig();
            const int spineIdx = rig->FindBoneIndex("Spine");

            AnimationClipDefinition aDef, bDef, cDef, actADef, actBDef;
            aDef.Id = "ca"; aDef.Name = "CA"; aDef.Duration = 1.0f;
            aDef.Channels = { MakeLinearBoneClip("CA", 1.0f, "Spine", glm::vec3(0, 1, 0), glm::vec3(4, 1, 0))->GetChannels()[0] };
            bDef.Id = "cb"; bDef.Name = "CB"; bDef.Duration = 1.0f;
            bDef.Channels = { MakeLinearBoneClip("CB", 1.0f, "Spine", glm::vec3(0, 1, 0), glm::vec3(0, 1, 0))->GetChannels()[0] };
            cDef.Id = "cc"; cDef.Name = "CC"; cDef.Duration = 1.0f;
            cDef.Channels = { MakeLinearBoneClip("CC", 1.0f, "Spine", glm::vec3(5, 1, 0), glm::vec3(5, 1, 0))->GetChannels()[0] };
            actADef.Id = "aa"; actADef.Name = "AA"; actADef.Duration = 1.0f;
            actADef.Channels = { MakeLinearBoneClip("AA", 1.0f, "UpperArm", glm::vec3(2, 1, 0), glm::vec3(2, 1, 0))->GetChannels()[0] };
            actBDef.Id = "ab"; actBDef.Name = "AB"; actBDef.Duration = 1.0f;
            actBDef.Channels = { MakeLinearBoneClip("AB", 1.0f, "UpperArm", glm::vec3(0, 3, 0), glm::vec3(0, 3, 0))->GetChannels()[0] };

            AnimatorControllerDefinition ctrl;
            ctrl.Id = "inert-ctrl"; ctrl.Name = "InertCtrl"; ctrl.EntryStateId = "sA";
            ctrl.Parameters = {
                { "pGoB", "GoB", AnimatorParameterType::Trigger, false },
                { "pGoC", "GoC", AnimatorParameterType::Trigger, false }
            };
            ctrl.States = {
                { "sA", "StateA", AnimationNodeType::Clip, "inline:a", 1.0f, true },
                { "sB", "StateB", AnimationNodeType::Clip, "inline:b", 1.0f, true },
                { "sC", "StateC", AnimationNodeType::Clip, "inline:c", 1.0f, true }
            };
            TransitionDefinition tAB;
            tAB.Id = "t-ab"; tAB.FromState = "sA"; tAB.ToState = "sB";
            tAB.CrossfadeSeconds = 0.2f; tAB.BlendMode = TransitionBlendMode::Inertialize;
            tAB.ConditionGroups = { { { { "pGoB", ConditionOperator::Triggered, true } } } };
            TransitionDefinition tBC;
            tBC.Id = "t-bc"; tBC.FromState = "sB"; tBC.ToState = "sC";
            tBC.CrossfadeSeconds = 0.2f; tBC.BlendMode = TransitionBlendMode::Inertialize;
            tBC.ConditionGroups = { { { { "pGoC", ConditionOperator::Triggered, true } } } };
            ctrl.Transitions = { tAB, tBC };
            ctrl.Actions = {
                { "actA", "ActA", "inline:actA", "", "", 1, 0.0f, 0.05f, 1.0f, false, TransitionBlendMode::Crossfade },
                { "actB", "ActB", "inline:actB", "", "", 5, 0.2f, 0.05f, 1.0f, false, TransitionBlendMode::Inertialize }
            };

            std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
                { "inline:a", BuildCoreTestClip(aDef, rig.get()) },
                { "inline:b", BuildCoreTestClip(bDef, rig.get()) },
                { "inline:c", BuildCoreTestClip(cDef, rig.get()) },
                { "inline:actA", BuildCoreTestClip(actADef, rig.get()) },
                { "inline:actB", BuildCoreTestClip(actBDef, rig.get()) }
            };

            auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "virtual/inert.axleasset", nullptr, &clips);
            ANIMATION_CHECK(sm != nullptr, "Inertialize controller compiles cleanly");
            Animator anim(rig);
            anim.SetStateMachine(sm);

            // Advance StateA to 0.5s (Spine.x = 2.0, velocity = +4.0/s)
            for (int i = 0; i < 30; ++i) anim.Update(1.0f / 60.0f);
            const float xBeforeCut = anim.GetCurrentPose().Transforms[static_cast<size_t>(spineIdx)].Translation.x;
            ANIMATION_CHECK(std::abs(xBeforeCut - 2.0f) < 0.05f, "StateA reaches x~=2.0 before inertialized cut");

            // Cut StateA -> StateB with Inertialize
            anim.SetTrigger("GoB");
            anim.Update(1.0f / 120.0f); // Very small step after cut
            ANIMATION_CHECK(!sm->IsTransitioning() && sm->GetCurrentStateName() == "StateB",
                            "Inertialize switches FSM immediately to single target state (no dual-clip crossfade)");
            const auto snapStart = anim.CaptureDebugSnapshot();
            ANIMATION_CHECK(snapStart.Inertializing && snapStart.BlendMode == TransitionBlendMode::Inertialize,
                            "Snapshot reports active Inertialize blending");
            const float xJustAfterCut = anim.GetCurrentPose().Transforms[static_cast<size_t>(spineIdx)].Translation.x;
            ANIMATION_CHECK(xJustAfterCut > 1.8f, "Quintic C1 Inertializer preserves continuity near entry without teleporting to StateB");

            // Interrupt mid-inertialization (around t=0.06s) -> StateC with Inertialize
            for (int i = 0; i < 6; ++i) anim.Update(1.0f / 120.0f);
            const float xMidBeforeRetrigger = anim.GetCurrentPose().Transforms[static_cast<size_t>(spineIdx)].Translation.x;
            anim.SetTrigger("GoC");
            anim.Update(1.0f / 240.0f);
            const float xMidAfterRetrigger = anim.GetCurrentPose().Transforms[static_cast<size_t>(spineIdx)].Translation.x;
            ANIMATION_CHECK(std::abs(xMidAfterRetrigger - xMidBeforeRetrigger) < 0.15f,
                            "Mid-inertialization cut preserves continuous pose without popping");

            // Complete full inertialize duration -> exact target value (0 offset remaining)
            for (int i = 0; i < 60; ++i) anim.Update(1.0f / 60.0f);
            const auto snapSettled = anim.CaptureDebugSnapshot();
            ANIMATION_CHECK(!snapSettled.Inertializing, "Inertializer deactivates for t >= duration");
            ANIMATION_CHECK(AnimationTests::Near(anim.GetCurrentPose().Transforms[static_cast<size_t>(spineIdx)].Translation, glm::vec3(5.0f, 1.0f, 0.0f), 1e-4f),
                            "Settled inertializer has exact zero residual offset");

            // Action interruption with FadeMode::Inertialize
            const int upperIdx = rig->FindBoneIndex("UpperArm");
            auto resA = anim.TriggerAction("ActA");
            ANIMATION_CHECK(resA.Status == ActionCommandStatus::Accepted, "Trigger ActA succeeds");
            anim.Update(0.05f);
            const float upperX_A = anim.GetCurrentPose().Transforms[static_cast<size_t>(upperIdx)].Translation.x;
            ANIMATION_CHECK(std::abs(upperX_A - 2.0f) < 0.05f, "ActA sets Upper.x = 2.0");
            auto resB = anim.TriggerAction("ActB");
            ANIMATION_CHECK(resB.Status == ActionCommandStatus::Accepted, "Higher-priority ActB with FadeMode::Inertialize interrupts ActA");
            anim.Update(1.0f / 240.0f);
            const float upperX_JustCut = anim.GetCurrentPose().Transforms[static_cast<size_t>(upperIdx)].Translation.x;
            ANIMATION_CHECK(upperX_JustCut > 1.7f, "Inertialized Action interruption starts near outgoing ActA pose");
            for (int i = 0; i < 20; ++i) anim.Update(1.0f / 60.0f);
            ANIMATION_CHECK(AnimationTests::Near(anim.GetCurrentPose().Transforms[static_cast<size_t>(upperIdx)].Translation, glm::vec3(0.0f, 3.0f, 0.0f), 1e-3f),
                            "Inertialized Action settles cleanly onto ActB target");
        }

        // 3. FloatCurve Blending, Snapshot Round-Trip, and Zero Steady-State Allocations (Standard + 256-Joint Rigs)
        {
            auto makeRigAndTestZeroAllocs = [&](size_t boneCount, const char* label) -> bool {
                auto rig = std::make_shared<Skeleton>(label);
                for (size_t i = 0; i < boneCount; ++i) {
                    Bone b;
                    b.Name = (i == 0) ? "Root" : ("Joint_" + std::to_string(i));
                    b.ParentID = (i == 0) ? -1 : static_cast<int32_t>(i - 1);
                    b.LocalTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.1f, 0.0f));
                    b.HasExplicitBindTRS = true;
                    b.BindTranslation = glm::vec3(0.0f, 0.1f, 0.0f);
                    rig->AddBone(b);
                }
                ANIMATION_CHECK(rig->RebuildDerivedData() && rig->IsTopologicallyOrdered(), "Test rig topological and valid");

                AnimationClipDefinition c1, c2, cAdd;
                c1.Id = "c1"; c1.Name = "C1"; c1.Duration = 1.0f;
                c1.Channels = { MakeLinearBoneClip("C1", 1.0f, "Root", glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f))->GetChannels()[0] };
                c1.Curves = { { "cid-1", "IKWeight", AnimationInterpolation::Linear, { { 0.0f, 0.0f }, { 1.0f, 1.0f } } } };

                c2.Id = "c2"; c2.Name = "C2"; c2.Duration = 1.0f;
                c2.Channels = { MakeLinearBoneClip("C2", 1.0f, "Root", glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f))->GetChannels()[0] };
                c2.Curves = { { "cid-2", "IKWeight", AnimationInterpolation::Linear, { { 0.0f, 0.2f }, { 1.0f, 0.2f } } } };

                cAdd.Id = "ca"; cAdd.Name = "CAdd"; cAdd.Duration = 1.0f;
                cAdd.Channels = { MakeLinearBoneClip("CAdd", 1.0f, "Root", glm::vec3(0.0f), glm::vec3(0.0f))->GetChannels()[0] };
                cAdd.Curves = { { "cid-a", "IKWeight", AnimationInterpolation::Linear, { { 0.0f, 0.5f }, { 1.0f, 0.5f } } } };

                AnimatorControllerDefinition ctrl;
                ctrl.Id = std::string("ctrl-") + label; ctrl.Name = label; ctrl.EntryStateId = "s1";
                ctrl.Parameters = {
                    { "pBlend", "Blend", AnimatorParameterType::Float, 0.0f },
                    { "pJump", "Jump", AnimatorParameterType::Trigger, false }
                };
                StateDefinition s1{ "s1", "Idle", AnimationNodeType::Clip, "inline:1", 1.0f, true };
                StateDefinition s2{ "s2", "Jump", AnimationNodeType::Clip, "inline:2", 1.0f, true };
                ctrl.States = { s1, s2 };
                TransitionDefinition tr;
                tr.Id = "tr"; tr.FromState = "s1"; tr.ToState = "s2"; tr.CrossfadeSeconds = 0.25f;
                tr.BlendMode = TransitionBlendMode::Inertialize;
                tr.ConditionGroups = { { { { "pJump", ConditionOperator::Triggered, true } } } };
                ctrl.Transitions = { tr };
                ctrl.Layers = { { "la", "AddCurve", AnimationLayerMode::Additive, 1.0f, "", "", "inline:add", "", 1.0f, true, false, 255 } };

                std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{
                    { "inline:1", BuildCoreTestClip(c1, rig.get()) },
                    { "inline:2", BuildCoreTestClip(c2, rig.get()) },
                    { "inline:add", BuildCoreTestClip(cAdd, rig.get()) }
                };
                auto sm = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "virtual/vm-perf.axleasset", nullptr, &clips);
                ANIMATION_CHECK(sm != nullptr, "Perf rig controller compiled");

                Animator anim(rig);
                anim.SetStateMachine(sm);
                anim.Update(0.5f); // At t=0.5: Base IKWeight=0.5 + AddCurve=0.5 => 1.0
                ANIMATION_CHECK(AnimationTests::Near(anim.GetCurveValue("IKWeight", -1.0f), 1.0f, 1e-3f),
                                "Base curve + Additive layer curve accumulate accurately");

                AnimatorStateSnapshot snap;
                anim.CaptureSnapshot(snap);
                const glm::vec3 rootAtSnap = anim.GetCurrentPose().Transforms[0].Translation;
                anim.SetTrigger("Jump");
                anim.Update(0.05f); // Mid-inertialize
                ANIMATION_CHECK(anim.RestoreSnapshot(snap, false), "Lossless RestoreSnapshot succeeds");
                ANIMATION_CHECK(AnimationTests::Near(anim.GetCurrentPose().Transforms[0].Translation, rootAtSnap, 1e-4f) &&
                                AnimationTests::Near(anim.GetCurveValue("IKWeight", -1.0f), 1.0f, 1e-3f),
                                "Lossless RestoreSnapshot restores exact pose and curve value");

                // Now warm up + trigger inertialization and track steady-state allocations over 120 ticks
                PoseEvalScratch workerScratch;
                anim.UpdateAndPrune(1.0f / 60.0f, workerScratch, 0);
                anim.ExecuteActiveOps(workerScratch, 0);
                anim.SetTrigger("Jump");

                g_SteadyAllocCount.store(0, std::memory_order_relaxed);
                g_TrackSteadyAllocs.store(true, std::memory_order_release);
                for (int frame = 0; frame < 120; ++frame) {
                    anim.UpdateAndPrune(1.0f / 60.0f, workerScratch, 0);
                    anim.ExecuteActiveOps(workerScratch, 0);
                }
                g_TrackSteadyAllocs.store(false, std::memory_order_release);
                const size_t allocs = g_SteadyAllocCount.load(std::memory_order_relaxed);
                ANIMATION_CHECK(allocs == 0, "Zero steady-state heap allocations across 120 VM ticks (curves + inertialize)");
                return true;
            };

            ANIMATION_CHECK(makeRigAndTestZeroAllocs(4, "StdRig"), "Standard rig VM + curves + inertialize zero-alloc passed");
            ANIMATION_CHECK(makeRigAndTestZeroAllocs(256, "Rig256"), "256-joint rig VM + curves + inertialize zero-alloc passed");
        }
        return true;
    }

}

int main() {
    if (!TestVertexLayoutAndCanonicalWeights()) return 1;
    if (!TestTangentCalculationAndHandedness()) return 1;
    if (!TestGeometryCodecV3AndMaterialSlots()) return 1;
    if (!TestClipSyncMarkersRootMotionAndKeySampling()) return 1;
    if (!TestMeshlessFbxAndGltfImportAndDependencies()) return 1;
    if (!TestBlendSpace2DTriangulationAndSyncMarkers()) return 1;
    if (!TestCompiledProgramAnyStateConditionGroupsAndLayers()) return 1;
    if (!TestFlyweightSharingLayoutHashAndZeroAllocSteadyState()) return 1;
    if (!TestGameplayEventTraversalArbitrationAndOverflow()) return 1;
    if (!TestTwoBoneFootIKAndBoundedPelvisSolver()) return 1;
    if (!TestOfflineCrossRigRetargetingMathAndValidation()) return 1;
    if (!TestJoint1024LimitTopologicalAndPoseMatrices()) return 1;
    if (!TestKeyCursorAndFloatCurveValidation()) return 1;
    if (!TestPoseGraphVMInertializationCurvesAndSnapshots()) return 1;
    std::cout << "AxleAnimationCoreTests: all pure-CPU animation foundation tests passed.\n";
    return 0;
}
