#pragma once
#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationPose.hpp>
#include <Kite/BlendSpace2D.hpp>
#include <Kite/BlendSpace2D.hpp>
#include <string>
#include <vector>
#include <memory>

namespace Kite {

    struct BlendSpacePoint1D {
        float Value = 0.0f; // Parameter coordinate (e.g. Speed 0.0, 2.0, 5.0)
        std::shared_ptr<AnimationClip> Clip;
    };

    class BlendSpace1D {
    public:
        BlendSpace1D() = default;
        explicit BlendSpace1D(std::string name) : m_Name(std::move(name)) {}

        const std::string& GetName() const { return m_Name; }
        void SetName(const std::string& name) { m_Name = name; }

        void AddPoint(float value, const std::shared_ptr<AnimationClip>& clip);
        void Clear();

        const std::vector<BlendSpacePoint1D>& GetPoints() const { return m_Points; }
        size_t GetPointCount() const { return m_Points.size(); }

        // Evaluate 1D weights without allocating.
        size_t EvaluateWeights(float parameter, BlendSampleWeight* outWeights, size_t maxOut) const;

        // Compute effective blended cycle duration at parameter
        float GetBlendedDuration(float parameter) const;

        // Sample blended pose with sync-marker / phase-matched time synchronization
        void SamplePose(float parameter, float time, const Skeleton& skeleton, AnimationPose& outPose, bool loop = true) const;

        // Zero-allocation scratch sampling using phase or raw time.
        void SamplePoseScratch(float parameter, float normalizedPhaseOrTime, bool inputIsPhase,
                               const Skeleton& skeleton,
                               const std::vector<const std::vector<int>*>& boneChannelMaps,
                               const std::vector<BoneTransform>& bindPose,
                               AnimationPose& scratch0, AnimationPose& scratch1,
                               AnimationPose& outPose, bool loop = true,
                               float* outDominantWeight = nullptr, uint32_t* outDominantPointIndex = nullptr) const;

    private:
        std::string m_Name;
        std::vector<BlendSpacePoint1D> m_Points;
    };

}
