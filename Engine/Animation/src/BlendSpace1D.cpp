#include <Axle/BlendSpace1D.hpp>
#include <algorithm>
#include <cmath>

namespace Axle {

    void BlendSpace1D::AddPoint(float value, const std::shared_ptr<AnimationClip>& clip) {
        if (!clip) return;

        BlendSpacePoint1D pt{ value, clip };
        // Insert maintaining sorted order by Value
        auto it = std::lower_bound(m_Points.begin(), m_Points.end(), pt,
            [](const BlendSpacePoint1D& a, const BlendSpacePoint1D& b) {
                return a.Value < b.Value;
            });
        m_Points.insert(it, pt);
    }

    void BlendSpace1D::Clear() {
        m_Points.clear();
    }

    size_t BlendSpace1D::EvaluateWeights(float parameter, BlendSampleWeight* outWeights, size_t maxOut) const {
        if (!outWeights || maxOut == 0 || m_Points.empty()) return 0;
        if (!std::isfinite(parameter) || m_Points.size() == 1 || parameter <= m_Points.front().Value) {
            outWeights[0] = { 0u, 1.0f };
            return 1;
        }
        if (parameter >= m_Points.back().Value) {
            outWeights[0] = { static_cast<uint32_t>(m_Points.size() - 1), 1.0f };
            return 1;
        }

        for (size_t i = 0; i < m_Points.size() - 1; ++i) {
            const float v0 = m_Points[i].Value;
            const float v1 = m_Points[i + 1].Value;
            if (parameter <= v1) {
                const float range = v1 - v0;
                const float factor = (range > 1e-6f) ? std::clamp((parameter - v0) / range, 0.0f, 1.0f) : 0.0f;
                size_t written = 0;
                if (1.0f - factor > 1e-6f && written < maxOut) {
                    outWeights[written++] = { static_cast<uint32_t>(i), 1.0f - factor };
                }
                if (factor > 1e-6f && written < maxOut) {
                    outWeights[written++] = { static_cast<uint32_t>(i + 1), factor };
                }
                if (written == 0) {
                    outWeights[0] = { static_cast<uint32_t>(i), 1.0f };
                    written = 1;
                }
                return written;
            }
        }
        outWeights[0] = { static_cast<uint32_t>(m_Points.size() - 1), 1.0f };
        return 1;
    }

    float BlendSpace1D::GetBlendedDuration(float parameter) const {
        if (m_Points.empty()) return 1.0f;
        std::array<BlendSampleWeight, 2> weights{};
        const size_t n = EvaluateWeights(parameter, weights.data(), weights.size());
        if (n == 0) return 1.0f;
        float total = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            total += weights[i].Weight * (m_Points[weights[i].PointIndex].Clip ? m_Points[weights[i].PointIndex].Clip->GetDuration() : 1.0f);
        }
        return total;
    }

    void BlendSpace1D::SamplePoseScratch(float parameter, float normalizedPhaseOrTime, bool inputIsPhase,
                                         const Skeleton& skeleton,
                                         const std::vector<const std::vector<int>*>& boneChannelMaps,
                                         const std::vector<BoneTransform>& bindPose,
                                         AnimationPose& scratch0, AnimationPose& scratch1,
                                         AnimationPose& outPose, bool loop,
                                         float* outDominantWeight, uint32_t* outDominantPointIndex) const {
        if (outDominantWeight) *outDominantWeight = 0.0f;
        if (outDominantPointIndex) *outDominantPointIndex = 0;

        if (m_Points.empty()) {
            outPose.InitFromSkeletonBindPose(skeleton);
            return;
        }

        std::array<BlendSampleWeight, 2> weights{};
        const size_t count = EvaluateWeights(parameter, weights.data(), weights.size());
        if (count == 0) {
            outPose.InitFromSkeletonBindPose(skeleton);
            return;
        }

        std::array<const AnimationClip*, 2> clips{};
        std::array<float, 2> wArr{};
        std::array<float, 2> times{};
        for (size_t i = 0; i < count; ++i) {
            const uint32_t pIdx = weights[i].PointIndex;
            clips[i] = m_Points[pIdx].Clip.get();
            wArr[i] = weights[i].Weight;
            if (outDominantWeight && weights[i].Weight > *outDominantWeight) {
                *outDominantWeight = weights[i].Weight;
                if (outDominantPointIndex) *outDominantPointIndex = pIdx;
            }
        }

        float blendedDur = 1.0f;
        BlendSpace2D::ComputeSyncAlignedTimes(clips.data(), wArr.data(), count,
                                              static_cast<double>(normalizedPhaseOrTime), inputIsPhase, loop,
                                              times.data(), blendedDur);

        auto sampleIdx = [&](size_t slot, AnimationPose& dst) {
            const uint32_t pIdx = weights[slot].PointIndex;
            if (pIdx < boneChannelMaps.size() && boneChannelMaps[pIdx] && !bindPose.empty()) {
                clips[slot]->SamplePosePrebound(times[slot], skeleton, *boneChannelMaps[pIdx], bindPose, dst, loop);
            } else {
                clips[slot]->SamplePose(times[slot], skeleton, dst, loop);
            }
        };

        if (count == 1) {
            sampleIdx(0, outPose);
            return;
        }

        sampleIdx(0, scratch0);
        sampleIdx(1, scratch1);
        AnimationPose::BlendInPlace(scratch0, scratch1, wArr[1], outPose);
    }

    void BlendSpace1D::SamplePose(float parameter, float time, const Skeleton& skeleton, AnimationPose& outPose, bool loop) const {
        AnimationPose s0(skeleton.GetBoneCount());
        AnimationPose s1(skeleton.GetBoneCount());
        std::vector<const std::vector<int>*> emptyMaps;
        std::vector<BoneTransform> emptyBind;
        SamplePoseScratch(parameter, time, false, skeleton, emptyMaps, emptyBind, s0, s1, outPose, loop);
    }

}
