#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalMorphTargets.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/Log.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

namespace Kite {

    bool SceneAnimationSystem::ResolveSkeletalMorphWeights(const SkeletalMesh& mesh,
                                                             const SkeletalMeshComponent& meshComp,
                                                             const AnimatorComponent* animator,
                                                             const CachedPresentationPose* cachedPose,
                                                             ResolvedSkeletalMorphFrame& outFrame) {
        outFrame = {};
        if (!mesh.HasMorphTargets()) {
            return false;
        }
        const SkeletalMorphTargetData* morphData = mesh.GetMorphData();
        if (!morphData || morphData->Targets.empty() || morphData->CSRDeltas.empty()) {
            return false;
        }

        const size_t targetCount = morphData->Targets.size();
        std::vector<float> currWeights(targetCount, 0.0f);
        std::vector<float> prevWeights(targetCount, 0.0f);
        for (size_t ti = 0u; ti < targetCount; ++ti) {
            const float defW = std::isfinite(morphData->Targets[ti].DefaultWeight)
                ? morphData->Targets[ti].DefaultWeight
                : 0.0f;
            currWeights[ti] = defW;
            prevWeights[ti] = defW;
        }

        bool hasCurveHistory = false;
        if (meshComp.EnableCurveDrivenMorphs && animator && animator->AnimatorInstance) {
            const auto& program = animator->AnimatorInstance->GetCompiledProgram();
            if (program && !program->CurveNames.empty()) {
                const std::vector<float>* currCurvesPtr = nullptr;
                const std::vector<float>* prevCurvesPtr = nullptr;
                std::vector<float> fallbackCurrCurves;
                if (cachedPose && !cachedPose->CurrCurves.empty()) {
                    currCurvesPtr = &cachedPose->CurrCurves;
                    if (cachedPose->HasCurveHistory && cachedPose->PrevCurves.size() == cachedPose->CurrCurves.size()) {
                        prevCurvesPtr = &cachedPose->PrevCurves;
                    }
                } else {
                    fallbackCurrCurves = animator->AnimatorInstance->GetCurveValues();
                    if (!fallbackCurrCurves.empty()) {
                        currCurvesPtr = &fallbackCurrCurves;
                        if (animator->HasPresentationHistory &&
                            animator->PrevTickCurves.size() == fallbackCurrCurves.size()) {
                            prevCurvesPtr = &animator->PrevTickCurves;
                        }
                    }
                }

                if (currCurvesPtr) {
                    for (size_t ti = 0u; ti < targetCount; ++ti) {
                        const int32_t curveIdx = program->FindCurveIndex(morphData->Targets[ti].Name);
                        if (curveIdx < 0 || static_cast<size_t>(curveIdx) >= currCurvesPtr->size()) {
                            continue;
                        }
                        const float cVal = (*currCurvesPtr)[static_cast<size_t>(curveIdx)];
                        if (std::isfinite(cVal)) {
                            currWeights[ti] = cVal;
                        }
                        if (prevCurvesPtr && static_cast<size_t>(curveIdx) < prevCurvesPtr->size()) {
                            const float pVal = (*prevCurvesPtr)[static_cast<size_t>(curveIdx)];
                            prevWeights[ti] = std::isfinite(pVal) ? pVal : currWeights[ti];
                            hasCurveHistory = true;
                        } else {
                            prevWeights[ti] = currWeights[ti];
                        }
                    }
                }
            }
        }

        for (const auto& [name, weight] : meshComp.MorphWeightOverrides) {
            if (!std::isfinite(weight)) {
                continue;
            }
            const int32_t targetIdx = morphData->FindTargetIndex(name);
            if (targetIdx >= 0 && static_cast<size_t>(targetIdx) < targetCount) {
                const size_t idx = static_cast<size_t>(targetIdx);
                currWeights[idx] = weight;
                if (!hasCurveHistory) {
                    prevWeights[idx] = weight;
                }
            }
        }

        std::vector<ResolvedSkeletalMorphWeight> candidates;
        candidates.reserve(targetCount);
        for (size_t ti = 0u; ti < targetCount; ++ti) {
            const float cw = currWeights[ti];
            const float pw = prevWeights[ti];
            if (std::abs(cw) > 1e-6f || std::abs(pw) > 1e-6f) {
                candidates.push_back(ResolvedSkeletalMorphWeight{
                    static_cast<uint32_t>(ti),
                    cw,
                    pw
                });
            }
        }

        if (candidates.empty()) {
            return false;
        }

        if (candidates.size() > kMaxActiveMorphTargetsPerDraw) {
            std::sort(candidates.begin(), candidates.end(),
                      [](const ResolvedSkeletalMorphWeight& a, const ResolvedSkeletalMorphWeight& b) {
                          const float ma = std::max(std::abs(a.CurrWeight), std::abs(a.PrevWeight));
                          const float mb = std::max(std::abs(b.CurrWeight), std::abs(b.PrevWeight));
                          if (ma != mb) return ma > mb;
                          return a.TargetIndex < b.TargetIndex;
                      });
            outFrame.PrunedTargetCount = static_cast<uint32_t>(candidates.size() - kMaxActiveMorphTargetsPerDraw);
            candidates.resize(kMaxActiveMorphTargetsPerDraw);

            static std::atomic<bool> s_LoggedPruneWarning{ false };
            if (!s_LoggedPruneWarning.exchange(true, std::memory_order_relaxed)) {
                KITE_CORE_WARN("SceneAnimationSystem: Pruned active morph targets to kMaxActiveMorphTargetsPerDraw ({}); "
                               "lowest-magnitude targets were dropped for this draw.",
                               kMaxActiveMorphTargetsPerDraw);
            }
        }

        std::sort(candidates.begin(), candidates.end(),
                  [](const ResolvedSkeletalMorphWeight& a, const ResolvedSkeletalMorphWeight& b) {
                      return a.TargetIndex < b.TargetIndex;
                  });

        glm::vec3 maxAbsDelta(0.0f);
        bool anyPrevDiffers = false;
        for (const auto& entry : candidates) {
            const float peakAbs = std::max(std::abs(entry.CurrWeight), std::abs(entry.PrevWeight));
            maxAbsDelta += peakAbs * morphData->Targets[entry.TargetIndex].MaxAbsPosDelta;
            if (std::abs(entry.CurrWeight - entry.PrevWeight) > 1e-6f) {
                anyPrevDiffers = true;
            }
        }

        outFrame.ActiveWeights = std::move(candidates);
        outFrame.ConservativeMaxAbsLocalDelta = maxAbsDelta;
        outFrame.HasPrevWeights = hasCurveHistory || anyPrevDiffers;
        return !outFrame.ActiveWeights.empty();
    }

} // namespace Kite
