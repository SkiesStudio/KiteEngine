#include <Kite/AnimationClipCooker.hpp>
#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/Path.hpp>

namespace Kite {

    SHA256Digest AnimationClipCooker::ComputeAnimationClipProductKey(uint64_t canonicalUUID,
                                                                     std::string_view normalizedPath,
                                                                     const SHA256Digest& sourceContentHash,
                                                                     const SHA256Digest& cookProfileHash) {
        SHA256Hasher h;
        h.UpdateLengthFramed("KiteAnimClipCookV1");
        h.UpdateU32(ProducerSchemaVersion);
        h.UpdateU64(canonicalUUID);
        h.UpdateLengthFramed(normalizedPath);
        h.Update(sourceContentHash.Bytes.data(), sourceContentHash.Bytes.size());
        h.Update(cookProfileHash.Bytes.data(), cookProfileHash.Bytes.size());
        return h.Finalize();
    }

    bool AnimationClipCooker::CookAnimationClipFromDefinition(const AnimationClipDefinition& def,
                                                              const SHA256Digest& productKey,
                                                              std::vector<uint8_t>& outKtdcBytes,
                                                              std::string& outError,
                                                              QuantizedClipCompressionStats* outStats) {
        outKtdcBytes.clear();
        outError.clear();

        const float tps = (def.FrameRate > 0.0f) ? def.FrameRate : 30.0f;
        AnimationClip clip(def.Name, def.Duration, tps);
        clip.SetEvents(def.Events);
        clip.SetSyncMarkers(def.SyncMarkers);
        clip.SetRootMotion(def.RootMotion);
        clip.SetCurves(def.Curves);

        std::vector<std::string> errors;
        if (!clip.ReplaceChannels(def.Channels, nullptr, &errors)) {
            outError = errors.empty() ? "AnimationClip channels failed validation before cooking" : errors.front();
            return false;
        }

        QuantizedAnimationClip quantized;
        if (!QuantizedAnimationClip::CompressFromClip(
                clip, def.CompatibilitySignature, quantized, outStats, &outError)) {
            if (outError.empty()) {
                outError = "QuantizedAnimationClip compression failed";
            }
            return false;
        }

        if (!quantized.SerializeToKTDC(productKey, outKtdcBytes, &outError)) {
            if (outError.empty()) {
                outError = "QuantizedAnimationClip KTDC serialization failed";
            }
            return false;
        }
        return true;
    }

    bool AnimationClipCooker::CookAnimationClipBinary(const std::filesystem::path& clipAssetPath,
                                                      const SHA256Digest& productKey,
                                                      std::vector<uint8_t>& outKtdcBytes,
                                                      std::string& outError,
                                                      QuantizedClipCompressionStats* outStats) {
        outKtdcBytes.clear();
        outError.clear();

        AnimationClipDefinition def;
        if (!AnimationAssetCodec::LoadAnimationClip(PathToUtf8(clipAssetPath), def, &outError)) {
            if (outError.empty()) {
                outError = "Failed loading AnimationClip asset: " + PathToUtf8(clipAssetPath);
            }
            return false;
        }

        return CookAnimationClipFromDefinition(def, productKey, outKtdcBytes, outError, outStats);
    }

} // namespace Kite
