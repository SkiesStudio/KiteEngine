#include "AnimationTestHarness.hpp"
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationClip.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/AnimationDocumentCommon.hpp>
#include <Axle/AnimationResources.hpp>
#include <Axle/AnimationStateMachine.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/GeometryTangents.hpp>
#include <Axle/SkeletalMesh.hpp>
#include <Axle/SkeletalMeshImporter.hpp>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <vector>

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

        // Native skeletal mesh definition round-trip + .skelmesh / .skeletalmesh loading via LoadAnimationMesh
        ScratchDir scratch("axle_anim_core_slots");
        SkeletonDefinition skelDef;
        skelDef.Id = "skel-id";
        skelDef.Name = "Rig";
        Bone root;
        root.Name = "Root";
        root.ParentID = -1;
        Bone spine;
        spine.Name = "Spine";
        spine.ParentID = 0;
        skelDef.Bones = { root, spine };
        skelDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(skelDef.Bones);

        SkeletalMeshDefinition meshDef;
        meshDef.Id = "mesh-id";
        meshDef.Name = "Hero";
        meshDef.SkeletonRef = "hero.skeleton";
        meshDef.GeometryRef = "hero.bin";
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

        // Save binary + skeleton + single-slot mesh under both .skelmesh and .skeletalmesh extensions
        meshDef.MaterialSlots = data.MaterialSlots;
        ANIMATION_CHECK(AnimationAssetCodec::SaveSkeleton((scratch.Path / "hero.skeleton").string(), skelDef, &err), "Save skeleton");
        ANIMATION_CHECK(AnimationAssetCodec::BakeSkeletalMeshGeometry((scratch.Path / "hero.bin").string(), data,
                                                                      skelDef.CompatibilitySignature, &err), "Bake geometry");
        for (const char* ext : { ".skelmesh", ".skeletalmesh" }) {
            const auto meshPath = (scratch.Path / (std::string("hero") + ext)).string();
            ANIMATION_CHECK(AnimationAssetCodec::SaveSkeletalMesh(meshPath, meshDef, &err), "Save native skeletal mesh extension");
            auto runtimeMesh = LoadAnimationMesh(meshPath, "", "", &err);
            ANIMATION_CHECK(runtimeMesh != nullptr && runtimeMesh->GetMaterialSlots().size() == 1 &&
                            runtimeMesh->GetMaterialSlots()[0].DefaultMaterialRef == "materials/body.axlemat",
                            "LoadAnimationMesh resolves native .skelmesh and .skeletalmesh files");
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
        SkeletonDefinition fallbackSkel;
        fallbackSkel.Id = "skel-fallback";
        fallbackSkel.Name = rig.GetName();
        fallbackSkel.Bones = rig.GetBones();
        fallbackSkel.CompatibilitySignature = clipDef.CompatibilitySignature;
        ctrlDef.SkeletonFallback = fallbackSkel;
        ctrlDef.InlineClips = { { "inline:walk", clipDef } };
        StateDefinition walkState;
        walkState.Id = "state-walk";
        walkState.Name = "Walk";
        walkState.NodeType = AnimationNodeType::Clip;
        walkState.MotionAssetRef = "inline:walk";
        ctrlDef.States = { walkState };

        auto compiled = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrlDef, nullptr, "", &err);
        ANIMATION_CHECK(compiled != nullptr, "Controller compiles with SyncMarkers and RootMotion");
        const auto compiledClip = compiled->GetStates().at("Walk").Clip;
        ANIMATION_CHECK(compiledClip != nullptr &&
                        compiledClip->GetSyncMarkers().size() == 2 &&
                        compiledClip->GetEvents().size() == 1 &&
                        compiledClip->GetRootMotion().Mode == RootMotionMode::LocomotionBone &&
                        compiledClip->GetRootMotion().LocomotionBone == "Hips",
                        "Compiled runtime clip retains Events, SyncMarkers, and RootMotion");

        const auto extracted = AnimationAssetCodec::ExtractDefinitionFromStateMachine(*compiled, &rig, &err);
        ANIMATION_CHECK(extracted.InlineClips.size() == 1 &&
                        extracted.InlineClips[0].Clip.SyncMarkers == clipDef.SyncMarkers &&
                        extracted.InlineClips[0].Clip.RootMotion == clipDef.RootMotion,
                        "Extracted controller snapshot retains SyncMarkers and RootMotion");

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

}

int main() {
    if (!TestVertexLayoutAndCanonicalWeights()) return 1;
    if (!TestTangentCalculationAndHandedness()) return 1;
    if (!TestGeometryCodecV3AndMaterialSlots()) return 1;
    if (!TestClipSyncMarkersRootMotionAndKeySampling()) return 1;
    std::cout << "AxleAnimationCoreTests: all pure-CPU animation foundation tests passed.\n";
    return 0;
}
