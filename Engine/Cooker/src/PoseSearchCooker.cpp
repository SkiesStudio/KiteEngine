#include <Kite/PoseSearchCooker.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationResources.hpp>
#include <Kite/Path.hpp>

namespace Kite {

    SHA256Digest PoseSearchCooker::ComputePoseSearchProductKey(uint64_t canonicalUUID,
                                                               std::string_view normalizedPath,
                                                               const SHA256Digest& sourceContentHash,
                                                               const SHA256Digest& cookProfileHash) {
        SHA256Hasher h;
        h.UpdateLengthFramed("KitePoseSearchCookV1");
        h.UpdateU32(ProducerSchemaVersion);
        h.UpdateU64(canonicalUUID);
        h.UpdateLengthFramed(normalizedPath);
        h.Update(sourceContentHash.Bytes.data(), sourceContentHash.Bytes.size());
        h.Update(cookProfileHash.Bytes.data(), cookProfileHash.Bytes.size());
        return h.Finalize();
    }

    bool PoseSearchCooker::CookPoseSearchDatabaseBinary(const std::filesystem::path& dbAssetPath,
                                                        const SHA256Digest& productKey,
                                                        std::vector<uint8_t>& outKtdcBytes,
                                                        std::string& outError) {
        outKtdcBytes.clear();
        outError.clear();

        const std::string ownerPath = PathToUtf8(dbAssetPath);
        PoseSearchDatabaseDefinition def;
        if (!AnimationAssetCodec::LoadPoseSearchDatabase(ownerPath, def, &outError)) {
            if (outError.empty()) {
                outError = "Failed loading PoseSearchDatabase asset: " + ownerPath;
            }
            return false;
        }

        auto rig = LoadAnimationSkeleton(def.SkeletonRef, ownerPath, &outError);
        if (!rig) {
            if (outError.empty()) {
                outError = "Failed loading PoseSearchDatabase skeleton: " + def.SkeletonRef;
            }
            return false;
        }

        std::vector<std::shared_ptr<const AnimationClip>> clips;
        clips.reserve(def.ClipRefs.size());
        for (const auto& clipRef : def.ClipRefs) {
            auto clip = LoadAnimationClipResource(clipRef, rig, ownerPath, &outError);
            if (!clip) {
                if (outError.empty()) {
                    outError = "Failed loading PoseSearchDatabase clip: " + clipRef;
                }
                return false;
            }
            clips.push_back(std::move(clip));
        }

        std::shared_ptr<PoseSearchDatabase> db;
        if (!PoseSearchDatabase::BuildFromClips(def, *rig, clips, db, &outError) || !db) {
            if (outError.empty()) {
                outError = "Failed building PoseSearchDatabase index";
            }
            return false;
        }

        if (!db->SerializeToKTDC(productKey, outKtdcBytes, &outError)) {
            if (outError.empty()) {
                outError = "Failed serializing PoseSearchDatabase KTDC POSE binary";
            }
            return false;
        }
        return true;
    }

} // namespace Kite
