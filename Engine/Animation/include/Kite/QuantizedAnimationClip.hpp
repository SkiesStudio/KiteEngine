#pragma once

#include <Kite/Export.hpp>
#include <Kite/AnimationClip.hpp>
#include <Kite/CryptoHash.hpp>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {

    inline constexpr char kAnimationClipKTDCDomain[4] = { 'A', 'N', 'I', 'M' };
    inline constexpr char kQuantizedClipSectionFourCC[4] = { 'Q', 'C', 'L', 'P' };
    inline constexpr uint32_t kQuantizedClipSchemaVersion = 1u;

    inline constexpr float kQuantizedClipMaxPosErrorMeters = 0.0005f;
    inline constexpr float kQuantizedClipMaxRotErrorRadians = 0.000872665f; // ~0.05 deg

    enum class QuantizedTrackMode : uint8_t {
        Empty = 0,
        Constant = 1,
        QuantizedLinear = 2,
        RawFloatFallback = 3
    };

    enum QuantizedTrackFlags : uint8_t {
        QTF_None = 0,
        QTF_FloatTimestamps = 1u << 0,
        QTF_CubicTangents = 1u << 1
    };

    struct QuantizedTrackDesc {
        QuantizedTrackMode Mode = QuantizedTrackMode::Empty;
        AnimationInterpolation Interpolation = AnimationInterpolation::Linear;
        uint8_t Flags = QTF_None;
        uint32_t KeyCount = 0;
        glm::vec4 ConstantValue{ 0.0f };
        glm::vec3 BoundsMin{ 0.0f };
        glm::vec3 BoundsExtent{ 0.0f };
        uint32_t TimeOffsetBytes = 0;
        uint32_t DataOffsetBytes = 0;
    };

    struct QuantizedChannelDesc {
        std::string BoneName;
        int BoneIndex = -1;
        QuantizedTrackDesc Position;
        QuantizedTrackDesc Rotation;
        QuantizedTrackDesc Scale;
    };

    struct QuantizedClipCompressionStats {
        uint64_t UncompressedKeyBytes = 0;
        uint64_t CompressedKTDCBytes = 0;
        uint32_t ChannelCount = 0;
        uint32_t ConstantTrackCount = 0;
        uint32_t QuantizedTrackCount = 0;
        uint32_t RawFallbackTrackCount = 0;
        float MaxPositionErrorMeters = 0.0f;
        float MaxRotationErrorRadians = 0.0f;
        float MaxScaleError = 0.0f;
    };

    /// Compact, contiguous quantized clip representation (KTDC domain 'ANIM', section 'QCLP').
    /// Designed for zero steady-state heap allocations during cursor-accelerated pose sampling
    /// and explicit RAII accounting under M24 MemoryTelemetry domain "AnimationClips".
    class QuantizedAnimationClip {
    public:
        QuantizedAnimationClip() = default;
        KITE_API ~QuantizedAnimationClip();

        KITE_API QuantizedAnimationClip(const QuantizedAnimationClip& other);
        KITE_API QuantizedAnimationClip& operator=(const QuantizedAnimationClip& other);
        KITE_API QuantizedAnimationClip(QuantizedAnimationClip&& other) noexcept;
        KITE_API QuantizedAnimationClip& operator=(QuantizedAnimationClip&& other) noexcept;

        KITE_API static bool CompressFromClip(const AnimationClip& src,
                                              const std::string& compatibilitySignature,
                                              QuantizedAnimationClip& outClip,
                                              QuantizedClipCompressionStats* outStats = nullptr,
                                              std::string* outError = nullptr);

        KITE_API bool SerializeToKTDC(const SHA256Digest& productKey,
                                      std::vector<uint8_t>& outBytes,
                                      std::string* outError = nullptr) const;

        KITE_API static bool DeserializeFromKTDC(std::span<const uint8_t> bytes,
                                                 std::shared_ptr<QuantizedAnimationClip>& outClip,
                                                 std::string* outError = nullptr);

        const std::string& GetName() const { return m_Name; }
        const std::string& GetCompatibilitySignature() const { return m_CompatibilitySignature; }
        float GetDuration() const { return m_Duration; }
        float GetTicksPerSecond() const { return m_TicksPerSecond; }

        size_t GetChannelCount() const { return m_Channels.size(); }
        const std::vector<QuantizedChannelDesc>& GetChannelDescs() const { return m_Channels; }
        KITE_API int FindChannelIndex(const std::string& boneName) const;
        KITE_API int FindChannelIndex(int boneIndex) const;

        const std::vector<AnimationEventDefinition>& GetEvents() const { return m_Events; }
        const std::vector<SyncMarkerDefinition>& GetSyncMarkers() const { return m_SyncMarkers; }
        const RootMotionConfig& GetRootMotion() const { return m_RootMotion; }
        const std::vector<AnimationFloatCurve>& GetCurves() const { return m_Curves; }

        KITE_API uint64_t GetMemoryUsageBytes() const noexcept { return m_TrackedTelemetryBytes; }
        KITE_API static uint32_t GetMemoryTelemetryDomainId();

        KITE_API float WrapTime(float time, bool loop = true) const;
        KITE_API bool Validate(const Skeleton* skeleton = nullptr, std::vector<std::string>* errors = nullptr) const;
        KITE_API void BuildBoneChannelMap(const Skeleton& skeleton, std::vector<int>& outBoneToChannel) const;

        KITE_API BoneTransform EvaluateChannelTransform(uint32_t channelIndex,
                                                      float time,
                                                      const BoneTransform& bind,
                                                      ChannelKeyCursor* cursor = nullptr) const;

        KITE_API bool SamplePosePrebound(float time,
                                         const Skeleton& skeleton,
                                         const std::vector<int>& boneToChannel,
                                         const std::vector<BoneTransform>& bindPose,
                                         AnimationPose& outPose,
                                         bool loop = true,
                                         ChannelKeyCursor* cursors = nullptr) const;

        KITE_API bool SamplePosePreboundMasked(float time,
                                               const Skeleton& skeleton,
                                               const std::vector<int>& boneToChannel,
                                               const std::vector<BoneTransform>& bindPose,
                                               const BoneLODPlan& lodPlan,
                                               AnimationPose& outPose,
                                               bool loop = true,
                                               ChannelKeyCursor* cursors = nullptr) const;

        KITE_API void SampleCurves(float time,
                                   bool loop,
                                   std::span<const int32_t> curveToProgramCurve,
                                   CurveKeyCursor* cursors,
                                   float* outProgramCurveValues,
                                   size_t programCurveCount) const;

        KITE_API bool SamplePose(float time,
                                 const Skeleton& skeleton,
                                 AnimationPose& outPose,
                                 bool loop = true) const;

        // Quantization building blocks exposed for unit tests
        KITE_API static void PackSmallestThreeQuat48(const glm::quat& q, uint8_t outBytes[6]) noexcept;
        KITE_API static glm::quat UnpackSmallestThreeQuat48(const uint8_t inBytes[6]) noexcept;

    private:
        void UpdateTelemetryAccounting() noexcept;
        void ReleaseTelemetryAccounting() noexcept;
        uint64_t ComputeResidentByteSize() const noexcept;

        std::string m_Name;
        std::string m_CompatibilitySignature;
        float m_Duration = 0.0f;
        float m_TicksPerSecond = 30.0f;
        std::vector<QuantizedChannelDesc> m_Channels;
        std::unordered_map<std::string, uint32_t> m_BoneChannelMap;
        std::vector<uint8_t> m_Blob;

        std::vector<AnimationEventDefinition> m_Events;
        std::vector<SyncMarkerDefinition> m_SyncMarkers;
        RootMotionConfig m_RootMotion;
        std::vector<AnimationFloatCurve> m_Curves;

        uint64_t m_TrackedTelemetryBytes = 0;
    };

} // namespace Kite
