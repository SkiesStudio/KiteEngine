#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/FileSystem.hpp>
#include <algorithm>
#include <unordered_set>

namespace Kite {

    bool AnimationAssetCodec::EncodePoseSearchDatabase(const PoseSearchDatabaseDefinition& def, AssetDocument& outDoc) {
        if (!def.Validate()) return false;
        outDoc.Kind = AssetKind::PoseSearchDatabase;
        auto root = std::make_shared<AssetBlock>();
        root->Type = "PoseSearchDatabase";
        root->SetUInt("version", def.SchemaVersion);
        root->SetString("id", def.Id);
        root->SetString("name", def.Name);
        root->SetString("skeletonRef", def.SkeletonRef);
        if (!def.CompatibilitySignature.empty()) root->SetString("compatibilitySignature", def.CompatibilitySignature);
        root->SetFloat("sampleRate", def.SampleRate);
        if (!def.PelvisBoneName.empty()) root->SetString("pelvisBone", def.PelvisBoneName);
        if (!def.LeftFootBoneName.empty()) root->SetString("leftFootBone", def.LeftFootBoneName);
        if (!def.RightFootBoneName.empty()) root->SetString("rightFootBone", def.RightFootBoneName);
        root->SetFloat("trajectoryWeight", def.TrajectoryWeight);
        root->SetFloat("poseWeight", def.PoseWeight);
        root->SetFloat("velocityWeight", def.VelocityWeight);
        root->SetFloat("continuingPoseBias", def.ContinuingPoseBias);
        root->SetFloat("inertializeDuration", def.InertializeDuration);

        for (const auto& clipRef : def.ClipRefs) {
            auto cBlk = std::make_shared<AssetBlock>();
            cBlk->Type = "Clip";
            cBlk->SetString("ref", clipRef);
            root->Children.push_back(std::move(cBlk));
        }

        outDoc.Root = root;
        return true;
    }

    bool AnimationAssetCodec::DecodePoseSearchDatabase(const AssetDocument& doc,
                                                       PoseSearchDatabaseDefinition& outDef,
                                                       std::string* outError) {
        if (!doc.Root || doc.Root->Type != "PoseSearchDatabase") {
            if (outError) *outError = "Document root is not of type PoseSearchDatabase";
            return false;
        }
        PoseSearchDatabaseDefinition cand;
        cand.SchemaVersion = doc.Root->GetUInt("version", 1u);
        cand.Id = doc.Root->GetString("id");
        cand.Name = doc.Root->GetString("name", "PoseSearchDatabase");
        cand.SkeletonRef = doc.Root->GetString("skeletonRef");
        cand.CompatibilitySignature = doc.Root->GetString("compatibilitySignature");
        cand.SampleRate = doc.Root->GetFloat("sampleRate", 30.0f);
        cand.PelvisBoneName = doc.Root->GetString("pelvisBone", "Hips");
        cand.LeftFootBoneName = doc.Root->GetString("leftFootBone", "LeftFoot");
        cand.RightFootBoneName = doc.Root->GetString("rightFootBone", "RightFoot");
        cand.TrajectoryWeight = doc.Root->GetFloat("trajectoryWeight", 1.5f);
        cand.PoseWeight = doc.Root->GetFloat("poseWeight", 1.0f);
        cand.VelocityWeight = doc.Root->GetFloat("velocityWeight", 0.75f);
        cand.ContinuingPoseBias = doc.Root->GetFloat("continuingPoseBias", -0.15f);
        cand.InertializeDuration = doc.Root->GetFloat("inertializeDuration", 0.2f);

        for (const auto& child : doc.Root->Children) {
            if (child->Type == "Clip") {
                cand.ClipRefs.push_back(child->GetString("ref"));
            }
        }

        std::vector<std::string> errors;
        if (!cand.Validate(&errors)) {
            if (outError) *outError = errors.empty() ? "Invalid PoseSearchDatabase asset" : errors.front();
            return false;
        }
        outDef = std::move(cand);
        return true;
    }

    bool AnimationAssetCodec::SavePoseSearchDatabase(const std::string& filepath,
                                                     const PoseSearchDatabaseDefinition& def,
                                                     std::string* outError) {
        AssetDocument doc;
        if (!EncodePoseSearchDatabase(def, doc)) {
            if (outError) *outError = "Failed to encode PoseSearchDatabase";
            return false;
        }
        const std::string text = AssetDSL::SerializeDocument(doc);
        return FileSystem::WriteIdentifiedTextFile(filepath, text, outError);
    }

    bool AnimationAssetCodec::LoadPoseSearchDatabase(const std::string& filepath,
                                                     PoseSearchDatabaseDefinition& outDef,
                                                     std::string* outError) {
        const std::string content = FileSystem::ReadTextFile(filepath);
        if (content.empty() && !FileSystem::Exists(filepath)) {
            if (outError) *outError = "PoseSearchDatabase file not found: " + filepath;
            return false;
        }
        AssetDocument doc;
        if (!AssetDSL::ParseSource(content, doc, outError)) {
            return false;
        }
        return DecodePoseSearchDatabase(doc, outDef, outError);
    }

    std::vector<AnimationDependencyEdge> AnimationAssetCodec::EnumerateAnimationDependencies(const PoseSearchDatabaseDefinition& def) {
        std::vector<AnimationDependencyEdge> edges;
        auto isExt = [](const std::string& r) {
            return !r.empty() && !r.starts_with("inline:") && !r.starts_with("procedural://");
        };
        if (isExt(def.SkeletonRef)) {
            edges.push_back({ "skeletonRef", def.SkeletonRef, AnimationDependencyKind::Skeleton, true });
        }
        std::unordered_set<std::string> seenClips;
        for (size_t i = 0; i < def.ClipRefs.size(); ++i) {
            if (isExt(def.ClipRefs[i]) && seenClips.insert(def.ClipRefs[i]).second) {
                edges.push_back({ "clips[" + std::to_string(i) + "].ref", def.ClipRefs[i], AnimationDependencyKind::AnimationClip, true });
            }
        }
        return edges;
    }

} // namespace Kite
