#include "PhysicsSceneInternal.hpp"

#ifdef JPH_DEBUG_RENDERER
#include <Jolt/Renderer/DebugRenderer.h>
#include <Jolt/Renderer/DebugRendererSimple.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>

namespace Kite {

    void PhysicsScene::DrawDebug(JPH::DebugRenderer& renderer, const PhysicsDrawSettings& settings) {
#ifndef JPH_DEBUG_RENDERER
        (void)renderer;
        (void)settings;
        return;
#else
        static std::mutex s_DebugRendererInstanceMutex;
        std::lock_guard<std::mutex> instanceLock(s_DebugRendererInstanceMutex);
        struct ScopedDebugRendererInstance {
            JPH::DebugRenderer* Prev = JPH::DebugRenderer::sInstance;
            explicit ScopedDebugRendererInstance(JPH::DebugRenderer* current) {
                JPH::DebugRenderer::sInstance = current;
            }
            ~ScopedDebugRendererInstance() {
                JPH::DebugRenderer::sInstance = Prev;
            }
        } scopedInstance(&renderer);

        JPH::BodyManager::DrawSettings joltSettings;
        joltSettings.mDrawShape = settings.DrawShapes;
        joltSettings.mDrawShapeWireframe = settings.DrawWireframe;
        joltSettings.mDrawBoundingBox = settings.DrawBoundingBoxes;
        joltSettings.mDrawVelocity = settings.DrawVelocity;
        joltSettings.mDrawCenterOfMassTransform = settings.DrawCenterOfMass;
        joltSettings.mDrawWorldTransform = settings.DrawWorldTransforms;
        if (settings.DrawSleepState) {
            joltSettings.mDrawShapeColor = JPH::BodyManager::EShapeColor::SleepColor;
        } else if (settings.DrawMaterialColors) {
            joltSettings.mDrawShapeColor = JPH::BodyManager::EShapeColor::MaterialColor;
        } else {
            joltSettings.mDrawShapeColor = JPH::BodyManager::EShapeColor::MotionTypeColor;
        }

        if (settings.DrawShapes || settings.DrawWireframe || settings.DrawBoundingBoxes ||
            settings.DrawVelocity || settings.DrawCenterOfMass || settings.DrawWorldTransforms) {
            m_PhysicsSystem.DrawBodies(joltSettings, &renderer);
        }

        if (settings.DrawConstraints) {
            m_PhysicsSystem.DrawConstraints(&renderer);
        }
        if (settings.DrawConstraintLimits) {
            m_PhysicsSystem.DrawConstraintLimits(&renderer);
        }

        if (settings.DrawContacts) {
            m_DebugContactScratch.clear();
            m_ContactCollector.CopyDebugContacts(m_DebugContactScratch);
            for (const auto& c : m_DebugContactScratch) {
                const JPH::Color col = c.IsTrigger ? JPH::Color(255, 210, 60, 255) : JPH::Color(80, 255, 120, 255);
                const glm::vec3 n = glm::length(c.Normal) > 1e-4f
                    ? glm::normalize(c.Normal)
                    : glm::vec3(0.0f, 1.0f, 0.0f);
                renderer.DrawLine(ToJoltRVec3(c.Point), ToJoltRVec3(c.Point + n * 0.35f), col);
                constexpr float r = 0.06f;
                renderer.DrawLine(ToJoltRVec3(c.Point - glm::vec3(r, 0.0f, 0.0f)), ToJoltRVec3(c.Point + glm::vec3(r, 0.0f, 0.0f)), col);
                renderer.DrawLine(ToJoltRVec3(c.Point - glm::vec3(0.0f, r, 0.0f)), ToJoltRVec3(c.Point + glm::vec3(0.0f, r, 0.0f)), col);
                renderer.DrawLine(ToJoltRVec3(c.Point - glm::vec3(0.0f, 0.0f, r)), ToJoltRVec3(c.Point + glm::vec3(0.0f, 0.0f, r)), col);
            }
        }

        if (settings.DrawQueryDebug) {
            auto toJoltColor = [](const glm::vec4& col) -> JPH::Color {
                auto byte = [](f32 c) -> JPH::uint8 {
                    return static_cast<JPH::uint8>(std::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f);
                };
                return JPH::Color(byte(col.r), byte(col.g), byte(col.b), byte(col.a));
            };
            std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
            for (const auto& prim : m_DebugDrawPrimitives) {
                renderer.DrawLine(ToJoltRVec3(prim.From), ToJoltRVec3(prim.To), toJoltColor(prim.Color));
            }
        }
#endif
    }

    void PhysicsScene::CollectDebugLines(std::vector<PhysicsDebugLineSegment>& outLines,
                                         const glm::vec3& cameraPos,
                                         const PhysicsDrawSettings& settings) {
        outLines.clear();
#ifndef JPH_DEBUG_RENDERER
        (void)cameraPos;
        (void)settings;
#else
        struct LineCollector final : public JPH::DebugRendererSimple {
            std::vector<PhysicsDebugLineSegment>& Lines;
            explicit LineCollector(std::vector<PhysicsDebugLineSegment>& out) : Lines(out) {}
            void DrawLine(JPH::RVec3Arg inFrom, JPH::RVec3Arg inTo, JPH::ColorArg inColor) override {
                if (Lines.size() >= 2000000u) return;
                const glm::vec3 from(static_cast<float>(inFrom.GetX()), static_cast<float>(inFrom.GetY()), static_cast<float>(inFrom.GetZ()));
                const glm::vec3 to(static_cast<float>(inTo.GetX()), static_cast<float>(inTo.GetY()), static_cast<float>(inTo.GetZ()));
                const glm::vec4 color(inColor.r / 255.0f, inColor.g / 255.0f, inColor.b / 255.0f, inColor.a / 255.0f);
                Lines.push_back(PhysicsDebugLineSegment{from, to, color});
            }
            void DrawText3D(JPH::RVec3Arg, const std::string_view&, JPH::ColorArg, float) override {}
        };
        LineCollector collector(outLines);
        collector.SetCameraPos(JPH::RVec3(cameraPos.x, cameraPos.y, cameraPos.z));
        collector.NextFrame();
        DrawDebug(collector, settings);
#endif
    }

    namespace {
        constexpr size_t kMaxTimedDebugLines = 16384;

        bool IsFiniteVec3Debug(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        void AppendDebugLineLocked(std::vector<PhysicsDebugPrimitiveLine>& dst,
                                   const glm::vec3& from,
                                   const glm::vec3& to,
                                   const glm::vec4& color,
                                   f32 durationSeconds) {
            if (!IsFiniteVec3Debug(from) || !IsFiniteVec3Debug(to) || dst.size() >= kMaxTimedDebugLines) {
                return;
            }
            const f32 ttl = std::isfinite(durationSeconds) && durationSeconds > 0.0f ? durationSeconds : 0.0f;
            dst.push_back(PhysicsDebugPrimitiveLine{
                from,
                to,
                color,
                ttl,
                ttl <= 0.0f
            });
        }

        void BuildOrthonormalBasis(const glm::vec3& axis, glm::vec3& outRight, glm::vec3& outForward) {
            const glm::vec3 ref = std::abs(axis.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
            outRight = glm::normalize(glm::cross(ref, axis));
            outForward = glm::normalize(glm::cross(axis, outRight));
        }
    } // namespace

    bool PhysicsScene::IsDebugToolsEnabled() {
#ifdef JPH_DEBUG_RENDERER
        return true;
#else
        return false;
#endif
    }

    void PhysicsScene::DrawDebugLine(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color, f32 durationSeconds) {
        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        AppendDebugLineLocked(m_DebugDrawPrimitives, from, to, color, durationSeconds);
    }

    void PhysicsScene::DrawDebugRay(const glm::vec3& origin, const glm::vec3& direction, f32 length,
                                    const glm::vec4& color, f32 durationSeconds) {
        if (!IsFiniteVec3Debug(origin) || !IsFiniteVec3Debug(direction) || !std::isfinite(length) || length <= 1e-5f) {
            return;
        }
        const f32 dirLen = glm::length(direction);
        if (!std::isfinite(dirLen) || dirLen <= 1e-6f) {
            return;
        }
        const glm::vec3 nDir = direction / dirLen;
        const glm::vec3 tip = origin + nDir * length;
        glm::vec3 right(0.0f), fwd(0.0f);
        BuildOrthonormalBasis(nDir, right, fwd);
        const f32 headSize = std::clamp(length * 0.08f, 0.03f, 0.25f);
        const glm::vec3 headBase = tip - nDir * headSize;

        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        AppendDebugLineLocked(m_DebugDrawPrimitives, origin, tip, color, durationSeconds);
        AppendDebugLineLocked(m_DebugDrawPrimitives, tip, headBase + right * (headSize * 0.5f), color, durationSeconds);
        AppendDebugLineLocked(m_DebugDrawPrimitives, tip, headBase - right * (headSize * 0.5f), color, durationSeconds);
    }

    void PhysicsScene::DrawDebugBox(const glm::vec3& center, const glm::vec3& halfExtents, const glm::quat& rotation,
                                    const glm::vec4& color, f32 durationSeconds) {
        if (!IsFiniteVec3Debug(center) || !IsFiniteVec3Debug(halfExtents)) {
            return;
        }
        const glm::vec3 h = glm::max(halfExtents, glm::vec3(0.001f));
        const glm::quat safeRot = glm::length(rotation) > 1e-5f ? glm::normalize(rotation) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        std::array<glm::vec3, 8> corners{};
        for (int i = 0; i < 8; ++i) {
            const glm::vec3 local(
                (i & 1) ? h.x : -h.x,
                (i & 2) ? h.y : -h.y,
                (i & 4) ? h.z : -h.z);
            corners[static_cast<size_t>(i)] = center + (safeRot * local);
        }
        static constexpr int kEdges[12][2] = {
            {0,1},{1,3},{3,2},{2,0},
            {4,5},{5,7},{7,6},{6,4},
            {0,4},{1,5},{2,6},{3,7}
        };
        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        for (const auto& edge : kEdges) {
            AppendDebugLineLocked(m_DebugDrawPrimitives, corners[edge[0]], corners[edge[1]], color, durationSeconds);
        }
    }

    void PhysicsScene::DrawDebugSphere(const glm::vec3& center, f32 radius, const glm::vec4& color,
                                       f32 durationSeconds, i32 segments) {
        if (!IsFiniteVec3Debug(center) || !std::isfinite(radius) || radius <= 0.0f) {
            return;
        }
        const i32 segs = std::clamp(segments, 6, 48);
        const f32 r = std::max(radius, 0.001f);
        constexpr f32 kTwoPi = 6.28318530718f;
        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        for (i32 i = 0; i < segs; ++i) {
            const f32 a0 = (static_cast<f32>(i) / static_cast<f32>(segs)) * kTwoPi;
            const f32 a1 = (static_cast<f32>(i + 1) / static_cast<f32>(segs)) * kTwoPi;
            const f32 c0 = std::cos(a0) * r, s0 = std::sin(a0) * r;
            const f32 c1 = std::cos(a1) * r, s1 = std::sin(a1) * r;
            AppendDebugLineLocked(m_DebugDrawPrimitives, center + glm::vec3(c0, s0, 0.0f), center + glm::vec3(c1, s1, 0.0f), color, durationSeconds);
            AppendDebugLineLocked(m_DebugDrawPrimitives, center + glm::vec3(c0, 0.0f, s0), center + glm::vec3(c1, 0.0f, s1), color, durationSeconds);
            AppendDebugLineLocked(m_DebugDrawPrimitives, center + glm::vec3(0.0f, c0, s0), center + glm::vec3(0.0f, c1, s1), color, durationSeconds);
        }
    }

    void PhysicsScene::DrawDebugCapsule(const glm::vec3& baseCenter, const glm::vec3& tipCenter, f32 radius,
                                        const glm::vec4& color, f32 durationSeconds, i32 segments) {
        if (!IsFiniteVec3Debug(baseCenter) || !IsFiniteVec3Debug(tipCenter) || !std::isfinite(radius) || radius <= 0.0f) {
            return;
        }
        const glm::vec3 delta = tipCenter - baseCenter;
        const f32 len = glm::length(delta);
        if (len <= 1e-4f) {
            DrawDebugSphere(baseCenter, radius, color, durationSeconds, segments);
            return;
        }
        const glm::vec3 up = delta / len;
        glm::vec3 right(0.0f), fwd(0.0f);
        BuildOrthonormalBasis(up, right, fwd);
        const f32 r = std::max(radius, 0.001f);
        const i32 segs = std::clamp(segments, 6, 32);
        constexpr f32 kPi = 3.14159265359f;
        constexpr f32 kTwoPi = 6.28318530718f;

        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        AppendDebugLineLocked(m_DebugDrawPrimitives, baseCenter + right * r, tipCenter + right * r, color, durationSeconds);
        AppendDebugLineLocked(m_DebugDrawPrimitives, baseCenter - right * r, tipCenter - right * r, color, durationSeconds);
        AppendDebugLineLocked(m_DebugDrawPrimitives, baseCenter + fwd * r, tipCenter + fwd * r, color, durationSeconds);
        AppendDebugLineLocked(m_DebugDrawPrimitives, baseCenter - fwd * r, tipCenter - fwd * r, color, durationSeconds);
        for (i32 i = 0; i < segs; ++i) {
            const f32 a0 = (static_cast<f32>(i) / static_cast<f32>(segs)) * kTwoPi;
            const f32 a1 = (static_cast<f32>(i + 1) / static_cast<f32>(segs)) * kTwoPi;
            const glm::vec3 p0 = (right * std::cos(a0) + fwd * std::sin(a0)) * r;
            const glm::vec3 p1 = (right * std::cos(a1) + fwd * std::sin(a1)) * r;
            AppendDebugLineLocked(m_DebugDrawPrimitives, baseCenter + p0, baseCenter + p1, color, durationSeconds);
            AppendDebugLineLocked(m_DebugDrawPrimitives, tipCenter + p0, tipCenter + p1, color, durationSeconds);
        }
        const i32 halfSegs = std::max(4, segs / 2);
        for (i32 i = 0; i < halfSegs; ++i) {
            const f32 t0 = (static_cast<f32>(i) / static_cast<f32>(halfSegs)) * kPi;
            const f32 t1 = (static_cast<f32>(i + 1) / static_cast<f32>(halfSegs)) * kPi;
            const glm::vec3 topR0 = tipCenter + (right * std::cos(t0) + up * std::sin(t0)) * r;
            const glm::vec3 topR1 = tipCenter + (right * std::cos(t1) + up * std::sin(t1)) * r;
            const glm::vec3 topF0 = tipCenter + (fwd * std::cos(t0) + up * std::sin(t0)) * r;
            const glm::vec3 topF1 = tipCenter + (fwd * std::cos(t1) + up * std::sin(t1)) * r;
            const glm::vec3 botR0 = baseCenter + (right * std::cos(t0) - up * std::sin(t0)) * r;
            const glm::vec3 botR1 = baseCenter + (right * std::cos(t1) - up * std::sin(t1)) * r;
            const glm::vec3 botF0 = baseCenter + (fwd * std::cos(t0) - up * std::sin(t0)) * r;
            const glm::vec3 botF1 = baseCenter + (fwd * std::cos(t1) - up * std::sin(t1)) * r;
            AppendDebugLineLocked(m_DebugDrawPrimitives, topR0, topR1, color, durationSeconds);
            AppendDebugLineLocked(m_DebugDrawPrimitives, topF0, topF1, color, durationSeconds);
            AppendDebugLineLocked(m_DebugDrawPrimitives, botR0, botR1, color, durationSeconds);
            AppendDebugLineLocked(m_DebugDrawPrimitives, botF0, botF1, color, durationSeconds);
        }
    }

    void PhysicsScene::TickDebugDraws(f32 deltaTimeSeconds) {
        const f32 dt = std::isfinite(deltaTimeSeconds) && deltaTimeSeconds > 0.0f ? deltaTimeSeconds : 0.0f;
        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        std::erase_if(m_DebugDrawPrimitives, [dt](PhysicsDebugPrimitiveLine& prim) {
            if (prim.SingleFrame) {
                return true;
            }
            if (dt > 0.0f) {
                prim.RemainingSeconds -= dt;
            }
            return prim.RemainingSeconds <= 0.0f;
        });
    }

    void PhysicsScene::ClearDebugDraws() {
        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        m_DebugDrawPrimitives.clear();
    }

    u32 PhysicsScene::GetActiveDebugDrawCount() const {
        std::lock_guard<std::mutex> lock(m_DebugDrawMutex);
        return static_cast<u32>(m_DebugDrawPrimitives.size());
    }

} // namespace Kite
