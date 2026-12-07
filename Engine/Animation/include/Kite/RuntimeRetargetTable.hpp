#pragma once

#include <Kite/Export.hpp>
#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AnimationPose.hpp>
#include <Kite/Skeleton.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Kite {

    struct RuntimeRetargetBoneEntry {
        int32_t TargetBoneIndex = -1;
        int32_t SourceBoneIndex = -1;
        glm::quat InvSrcRefGlobalRot{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::quat TgtRefGlobalRot{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 SrcRefLocalPos{ 0.0f };
        glm::vec3 TgtRefLocalPos{ 0.0f };
        bool IsRootMapped = false;
    };

    /// Caller-owned reusable scratch for zero-allocation steady-state runtime retargeting.
    struct RuntimeRetargetScratch {
        std::vector<glm::quat> SrcGlobalRot;
        std::vector<glm::quat> TgtGlobalRot;
        AnimationPose SrcLocalPose;

        KITE_API void EnsureCapacity(size_t srcBoneCount, size_t tgtBoneCount);
    };

    /// Immutable precompiled mapping table between a source Skeleton and target Skeleton.
    /// Compiled from AnimationRetargetProfileDefinition and shared across PoseVM workers.
    class RuntimeRetargetTable {
    public:
        KITE_API static std::shared_ptr<const RuntimeRetargetTable> Compile(
            const AnimationRetargetProfileDefinition& profile,
            std::shared_ptr<const Skeleton> sourceRig,
            std::shared_ptr<const Skeleton> targetRig,
            std::string* outDiagnostic = nullptr,
            std::vector<std::string>* outWarnings = nullptr);

        KITE_API bool Evaluate(const AnimationPose& sourceLocalPose,
                               AnimationPose& outTargetLocalPose,
                               RuntimeRetargetScratch& scratch) const;

        KITE_API bool EvaluateFromClip(const AnimationClip& sourceClip,
                                       float timeSeconds,
                                       bool loop,
                                       AnimationPose& outTargetLocalPose,
                                       RuntimeRetargetScratch& scratch,
                                       const std::vector<int>* preboundSourceBoneToChannel = nullptr,
                                       ChannelKeyCursor* cursors = nullptr) const;

        const std::shared_ptr<const Skeleton>& GetSourceRig() const noexcept { return m_SourceRig; }
        const std::shared_ptr<const Skeleton>& GetTargetRig() const noexcept { return m_TargetRig; }
        const std::vector<BoneTransform>& GetTargetRefLocalPose() const noexcept { return m_TargetRefLocal; }
        const std::vector<RuntimeRetargetBoneEntry>& GetMappedEntries() const noexcept { return m_Entries; }
        const std::vector<int32_t>& GetTargetToEntryMap() const noexcept { return m_TargetToEntry; }
        const AnimationId& GetProfileId() const noexcept { return m_ProfileId; }
        const std::string& GetSourceRigSignature() const noexcept { return m_SourceRigSignature; }
        const std::string& GetTargetRigSignature() const noexcept { return m_TargetRigSignature; }
        float GetEffectiveRootTranslationScale() const noexcept { return m_EffectiveRootTransScale; }
        RetargetRootTranslationPolicy GetRootTranslationPolicy() const noexcept { return m_RootPolicy; }
        bool HasMissingCoreChainWarning() const noexcept { return m_MissingCoreChainWarning; }

    private:
        AnimationId m_ProfileId;
        std::string m_SourceRigSignature;
        std::string m_TargetRigSignature;
        std::shared_ptr<const Skeleton> m_SourceRig;
        std::shared_ptr<const Skeleton> m_TargetRig;

        std::vector<size_t> m_SourceEvalOrder;
        std::vector<size_t> m_TargetEvalOrder;
        std::vector<BoneTransform> m_SourceRefLocal;
        std::vector<BoneTransform> m_TargetRefLocal;
        std::vector<int32_t> m_TargetToEntry;
        std::vector<RuntimeRetargetBoneEntry> m_Entries;

        glm::quat m_BasisRot{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::quat m_InvBasisRot{ 1.0f, 0.0f, 0.0f, 0.0f };
        RetargetRootTranslationPolicy m_RootPolicy = RetargetRootTranslationPolicy::TransferProportional;
        float m_EffectiveRootTransScale = 1.0f;
        bool m_MissingCoreChainWarning = false;
    };

} // namespace Kite
