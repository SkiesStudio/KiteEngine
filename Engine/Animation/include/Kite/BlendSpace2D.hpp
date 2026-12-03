#pragma once
#include <Kite/Export.hpp>

#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationPose.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Kite {

    struct BlendSampleWeight {
        uint32_t PointIndex = 0;
        float Weight = 0.0f;
    };

    struct BlendSpacePoint2D {
        AnimationId Id;
        glm::vec2 Position{ 0.0f, 0.0f };
        std::shared_ptr<const AnimationClip> Clip;
    };

    struct BlendTriangle2D {
        uint32_t A = 0;
        uint32_t B = 0;
        uint32_t C = 0;
    };

    struct BlendEdge2D {
        uint32_t A = 0;
        uint32_t B = 0;
    };

    /// Pure CPU 2D Blend Space using deterministic Delaunay triangulation,
    /// collinear segment projection fallback, and sync-marker phase alignment.
    class BlendSpace2D {
    public:
        static constexpr size_t MaxActiveSamples = 8;

        BlendSpace2D() = default;
        explicit BlendSpace2D(std::string name) : m_Name(std::move(name)) {}

        const std::string& GetName() const { return m_Name; }
        void SetName(const std::string& name) { m_Name = name; }

        KITE_API bool AddPoint(glm::vec2 position, const std::shared_ptr<const AnimationClip>& clip,
                      const AnimationId& id = "", std::string* diagnostic = nullptr);
        KITE_API void Clear();

        const std::vector<BlendSpacePoint2D>& GetPoints() const { return m_Points; }
        size_t GetPointCount() const { return m_Points.size(); }
        bool IsCollinear() const { return m_IsCollinear; }
        const std::vector<BlendTriangle2D>& GetTriangles() const { return m_Triangles; }
        const std::vector<BlendEdge2D>& GetConvexHullEdges() const { return m_HullEdges; }

        /// Evaluate deterministic normalized weights (zero allocation).
        KITE_API size_t EvaluateWeights(glm::vec2 parameter, BlendSampleWeight* outWeights, size_t maxOut) const;

        /// Convenience vector-returning overload for callers/tests.
        KITE_API std::vector<BlendSampleWeight> EvaluateWeights(glm::vec2 parameter) const;

        /// Compute effective blended cycle duration at 2D parameter.
        KITE_API float GetBlendedDuration(glm::vec2 parameter) const;

        /// Sample blended pose with sync-marker phase alignment (or normalized-phase fallback).
        KITE_API void SamplePose(glm::vec2 parameter, float normalizedPhaseOrTime, bool inputIsPhase,
                        const Skeleton& skeleton, AnimationPose& outPose, bool loop = true) const;

        /// Zero-allocation sampling using pre-bound clips and caller-owned scratch buffers.
        KITE_API void SamplePoseScratch(glm::vec2 parameter, float normalizedPhaseOrTime, bool inputIsPhase,
                               const Skeleton& skeleton,
                               const std::vector<const std::vector<int>*>& boneChannelMaps,
                               const std::vector<BoneTransform>& bindPose,
                               AnimationPose* scratchPoses, size_t scratchPoseCapacity,
                               AnimationPose& outPose, bool loop = true,
                               float* outDominantWeight = nullptr, uint32_t* outDominantPointIndex = nullptr) const;

        /// Shared sync-marker phase alignment helper for 1D and 2D blend nodes.
        KITE_API static void ComputeSyncAlignedTimes(const AnimationClip* const* clips,
                                            const float* weights,
                                            size_t count,
                                            double phaseOrTime,
                                            bool inputIsPhase,
                                            bool loop,
                                            float* outTimes,
                                            float& outBlendedDuration);

        /// Shared dominant-hemisphere NLERP pose blend helper (zero allocation when outPose is pre-sized).
        KITE_API static bool BlendPosesWeighted(const AnimationPose* const* poses,
                                       const float* weights,
                                       size_t count,
                                       AnimationPose& outPose);

    private:
        KITE_API void RebuildTopology();

        std::string m_Name;
        std::vector<BlendSpacePoint2D> m_Points;
        bool m_IsCollinear = false;
        glm::vec2 m_CollinearOrigin{ 0.0f };
        glm::vec2 m_CollinearAxis{ 1.0f, 0.0f };
        struct CollinearEntry {
            uint32_t PointIndex = 0;
            float Projection = 0.0f;
        };
        std::vector<CollinearEntry> m_CollinearOrder;
        std::vector<BlendTriangle2D> m_Triangles;
        std::vector<BlendEdge2D> m_HullEdges;
    };

}
