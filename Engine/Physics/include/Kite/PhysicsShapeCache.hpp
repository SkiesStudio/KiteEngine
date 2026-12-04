#pragma once

#include <Kite/Types.hpp>
#include <Kite/PhysicsHandles.hpp>
#include <Kite/PhysicsMath.hpp>
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <mutex>
#include <unordered_map>

namespace Kite {

    enum class PhysicsShapeKind : u8 {
        Box = 0,
        Sphere = 1,
        Capsule = 2,
        Cylinder = 3,
        Cone = 4,
        Plane = 5,
        ConvexHull = 6,
        Mesh = 7,
        HeightField = 8
    };

    struct ShapeDesc {
        PhysicsShapeKind Kind = PhysicsShapeKind::Box;
        glm::vec3 HalfExtent{ 0.5f };
        f32 Radius = 0.5f;
        f32 HalfHeight = 0.5f;
        u8 CapsuleAxis = 1; // 0=X, 1=Y, 2=Z
        glm::vec3 PlaneNormal{ 0.0f, 1.0f, 0.0f };
        f32 PlaneHalfExtent = 100.0f;
        glm::vec3 Offset{ 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 Scale{ 1.0f };
        f32 HullTolerance = 1.0e-3f;
        f32 MaxConvexRadius = 0.05f;
        bool HasCustomMaterial = false;
        bool IsTrigger = false;
        u64 MaterialAssetID = 0;
        u32 SurfaceTagId = 0;
        f32 Friction = 0.5f;
        f32 Restitution = 0.0f;
        f32 Density = 1000.0f;
        PhysicsCombineMode FrictionCombine = PhysicsCombineMode::Average;
        PhysicsCombineMode RestitutionCombine = PhysicsCombineMode::Max;
        u64 MaterialKey = 0;
        u64 GeometryHash = 0;
        std::string CookedShapePath;
        u64 CookedShapeHash = 0;
    };

    struct PhysicsShapeCacheStats {
        u64 CacheHits = 0;
        u64 CacheMisses = 0;
        size_t EntryCount = 0;
        u64 Evictions = 0;
        size_t MaxCachedShapes = 4096;
    };

    /**
     * @brief Thread-safe JPH::ShapeRefC deduplication cache keyed by quantized shape descriptor.
     */
    class PhysicsShapeCache {
    public:
        static ShapeDesc Sanitize(const ShapeDesc& raw) {
            auto cleanZero = [](float v) -> float { return (v == 0.0f) ? 0.0f : v; };
            ShapeDesc s = raw;

            const auto safeVec3 = [&](const glm::vec3& v, const glm::vec3& fallback) -> glm::vec3 {
                if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) return fallback;
                return { cleanZero(v.x), cleanZero(v.y), cleanZero(v.z) };
            };

            const glm::vec3 absExt = glm::abs(safeVec3(raw.HalfExtent, glm::vec3(0.5f)));
            s.HalfExtent = {
                cleanZero(std::max(0.005f, absExt.x)),
                cleanZero(std::max(0.005f, absExt.y)),
                cleanZero(std::max(0.005f, absExt.z))
            };
            s.Radius = cleanZero(std::max(0.005f, std::isfinite(raw.Radius) ? std::abs(raw.Radius) : 0.5f));
            s.HalfHeight = cleanZero(std::max(0.005f, std::isfinite(raw.HalfHeight) ? std::abs(raw.HalfHeight) : 0.5f));
            s.CapsuleAxis = (raw.CapsuleAxis <= 2u) ? raw.CapsuleAxis : 1u;

            glm::vec3 normal = safeVec3(raw.PlaneNormal, glm::vec3(0.0f, 1.0f, 0.0f));
            const float nLenSq = glm::dot(normal, normal);
            normal = (nLenSq > 1e-8f) ? (normal / std::sqrt(nLenSq)) : glm::vec3(0.0f, 1.0f, 0.0f);
            s.PlaneNormal = { cleanZero(normal.x), cleanZero(normal.y), cleanZero(normal.z) };
            s.PlaneHalfExtent = cleanZero(std::max(0.005f,
                (std::isfinite(raw.PlaneHalfExtent) && raw.PlaneHalfExtent > 0.0f)
                    ? std::abs(raw.PlaneHalfExtent)
                    : 100.0f));

            s.Offset = safeVec3(raw.Offset, glm::vec3(0.0f));

            glm::quat q = raw.Rotation;
            if (!std::isfinite(q.w) || !std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z)) {
                q = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            } else {
                const float qLenSq = glm::dot(q, q);
                q = (qLenSq > 1e-8f) ? (q / std::sqrt(qLenSq)) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            }
            if (q.w < 0.0f || (q.w == 0.0f && (q.x < 0.0f || (q.x == 0.0f && (q.y < 0.0f || (q.y == 0.0f && q.z < 0.0f)))))) {
                q = -q;
            }
            s.Rotation = glm::quat(cleanZero(q.w), cleanZero(q.x), cleanZero(q.y), cleanZero(q.z));

            const glm::vec3 absScale = glm::abs(safeVec3(raw.Scale, glm::vec3(1.0f)));
            s.Scale = {
                cleanZero(std::max(0.005f, absScale.x)),
                cleanZero(std::max(0.005f, absScale.y)),
                cleanZero(std::max(0.005f, absScale.z))
            };
            s.HullTolerance = cleanZero(std::max(1.0e-5f, std::isfinite(raw.HullTolerance) ? raw.HullTolerance : 1.0e-3f));
            s.MaxConvexRadius = cleanZero(std::max(0.0f, std::isfinite(raw.MaxConvexRadius) ? raw.MaxConvexRadius : 0.05f));

            s.Friction = cleanZero(std::max(0.0f, std::isfinite(raw.Friction) ? raw.Friction : 0.5f));
            s.Restitution = cleanZero(std::clamp(std::isfinite(raw.Restitution) ? raw.Restitution : 0.0f, 0.0f, 1.0f));
            s.Density = cleanZero((std::isfinite(raw.Density) && raw.Density > 0.0f) ? raw.Density : 1000.0f);

            if (s.HasCustomMaterial || s.IsTrigger || std::abs(s.Density - 1000.0f) > 1e-4f) {
                auto mixFn = [](u64 h, u64 v) -> u64 {
                    h ^= v;
                    h *= 1099511628211ull;
                    return h;
                };
                u64 mk = 14695981039346656037ull;
                mk = mixFn(mk, s.HasCustomMaterial ? 1ull : 2ull);
                mk = mixFn(mk, s.IsTrigger ? 1ull : 0ull);
                mk = mixFn(mk, s.MaterialAssetID);
                mk = mixFn(mk, static_cast<u64>(s.SurfaceTagId));
                mk = mixFn(mk, static_cast<u64>(Quantize(s.Friction)));
                mk = mixFn(mk, static_cast<u64>(Quantize(s.Restitution)));
                mk = mixFn(mk, static_cast<u64>(Quantize(s.Density)));
                mk = mixFn(mk, static_cast<u64>(s.FrictionCombine));
                mk = mixFn(mk, static_cast<u64>(s.RestitutionCombine));
                s.MaterialKey = (mk == 0ull) ? 1ull : mk;
            }
            if (!s.CookedShapePath.empty() && s.CookedShapeHash == 0ull) {
                u64 ch = 14695981039346656037ull;
                for (unsigned char c : s.CookedShapePath) {
                    ch ^= static_cast<u64>(c);
                    ch *= 1099511628211ull;
                }
                s.CookedShapeHash = (ch == 0ull) ? 1ull : ch;
            }
            if (s.GeometryHash == 0ull && s.CookedShapeHash != 0ull) {
                s.GeometryHash = s.CookedShapeHash;
            }
            return s;
        }

        void SetMaxCachedShapes(size_t maxShapes) {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_MaxCachedShapes = std::max<size_t>(1u, maxShapes);
            EvictIfNeededLocked();
        }

        size_t GetMaxCachedShapes() const {
            std::lock_guard<std::mutex> lock(m_Mutex);
            return m_MaxCachedShapes;
        }

        template<typename BuilderFn>
        JPH::ShapeRefC GetOrCreate(const ShapeDesc& rawDesc, BuilderFn&& builder) {
            const ShapeDesc sanitized = Sanitize(rawDesc);
            const ShapeKey key = MakeKey(sanitized);

            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                if (auto it = m_Entries.find(key); it != m_Entries.end()) {
                    ++m_CacheHits;
                    return it->second;
                }
            }

            // Build outside lock so shape construction does not stall unrelated threads.
            JPH::ShapeRefC built = builder(sanitized);
            if (!built) {
                return nullptr;
            }

            std::lock_guard<std::mutex> lock(m_Mutex);
            if (auto it = m_Entries.find(key); it != m_Entries.end()) {
                ++m_CacheHits;
                return it->second;
            }

            ++m_CacheMisses;
            EvictIfNeededLocked();
            m_Entries.emplace(key, built);
            m_InsertionOrder.push_back(key);
            return built;
        }

        void Clear() {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Entries.clear();
            m_InsertionOrder.clear();
        }

        void ResetTelemetry() {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_CacheHits = 0;
            m_CacheMisses = 0;
            m_Evictions = 0;
        }

        PhysicsShapeCacheStats GetStats() const {
            std::lock_guard<std::mutex> lock(m_Mutex);
            return PhysicsShapeCacheStats{
                m_CacheHits,
                m_CacheMisses,
                m_Entries.size(),
                m_Evictions,
                m_MaxCachedShapes
            };
        }

    private:
        struct ShapeKey {
            u8 Kind = 0;
            u8 Axis = 1;
            int64_t A[3] = { 0, 0, 0 }; // Extent / (Radius, HalfHeight, 0) / PlaneNormal
            int64_t Extra = 0;          // PlaneHalfExtent
            int64_t Offset[3] = { 0, 0, 0 };
            int64_t Rot[4] = { 0, 0, 0, 10000 };
            int64_t Scale[3] = { 10000, 10000, 10000 };
            u64 MaterialKey = 0;
            u64 GeometryHash = 0;

            bool operator==(const ShapeKey& other) const = default;
        };

        struct ShapeKeyHash {
            size_t operator()(const ShapeKey& k) const noexcept {
                size_t h = 14695981039346656037ull;
                auto mix = [&](uint64_t v) {
                    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
                };
                mix(static_cast<uint64_t>(k.Kind) | (static_cast<uint64_t>(k.Axis) << 8));
                for (int64_t v : k.A) mix(static_cast<uint64_t>(v));
                mix(static_cast<uint64_t>(k.Extra));
                for (int64_t v : k.Offset) mix(static_cast<uint64_t>(v));
                for (int64_t v : k.Rot) mix(static_cast<uint64_t>(v));
                for (int64_t v : k.Scale) mix(static_cast<uint64_t>(v));
                mix(k.MaterialKey);
                mix(k.GeometryHash);
                return h;
            }
        };

        static int64_t Quantize(float value) {
            return static_cast<int64_t>(std::llround(static_cast<double>(value) * 10000.0));
        }

        static ShapeKey MakeKey(const ShapeDesc& s) {
            ShapeKey k;
            k.Kind = static_cast<u8>(s.Kind);
            k.MaterialKey = s.MaterialKey;
            k.GeometryHash = s.GeometryHash;
            k.Offset[0] = Quantize(s.Offset.x);
            k.Offset[1] = Quantize(s.Offset.y);
            k.Offset[2] = Quantize(s.Offset.z);
            k.Rot[0] = Quantize(s.Rotation.x);
            k.Rot[1] = Quantize(s.Rotation.y);
            k.Rot[2] = Quantize(s.Rotation.z);
            k.Rot[3] = Quantize(s.Rotation.w);
            k.Scale[0] = Quantize(s.Scale.x);
            k.Scale[1] = Quantize(s.Scale.y);
            k.Scale[2] = Quantize(s.Scale.z);

            switch (s.Kind) {
                case PhysicsShapeKind::Box:
                    k.A[0] = Quantize(s.HalfExtent.x);
                    k.A[1] = Quantize(s.HalfExtent.y);
                    k.A[2] = Quantize(s.HalfExtent.z);
                    break;
                case PhysicsShapeKind::Sphere:
                    k.A[0] = Quantize(s.Radius);
                    break;
                case PhysicsShapeKind::Capsule:
                    k.Axis = s.CapsuleAxis;
                    k.A[0] = Quantize(s.Radius);
                    k.A[1] = Quantize(s.HalfHeight);
                    break;
                case PhysicsShapeKind::Cylinder:
                case PhysicsShapeKind::Cone:
                    k.A[0] = Quantize(s.Radius);
                    k.A[1] = Quantize(s.HalfHeight);
                    break;
                case PhysicsShapeKind::Plane:
                    k.A[0] = Quantize(s.PlaneNormal.x);
                    k.A[1] = Quantize(s.PlaneNormal.y);
                    k.A[2] = Quantize(s.PlaneNormal.z);
                    k.Extra = Quantize(s.PlaneHalfExtent);
                    break;
                case PhysicsShapeKind::ConvexHull:
                case PhysicsShapeKind::Mesh:
                case PhysicsShapeKind::HeightField:
                    k.A[0] = Quantize(s.HalfExtent.x);
                    k.A[1] = Quantize(s.HalfExtent.y);
                    k.A[2] = Quantize(s.HalfExtent.z);
                    break;
            }
            return k;
        }

        void EvictIfNeededLocked() {
            if (m_Entries.size() < m_MaxCachedShapes) return;
            const size_t scanCount = m_InsertionOrder.size();
            for (size_t i = 0; i < scanCount && m_Entries.size() >= m_MaxCachedShapes; ++i) {
                const ShapeKey key = m_InsertionOrder.front();
                m_InsertionOrder.pop_front();
                auto it = m_Entries.find(key);
                if (it == m_Entries.end()) continue;
                if (it->second && it->second->GetRefCount() == 1) {
                    m_Entries.erase(it);
                    ++m_Evictions;
                } else {
                    m_InsertionOrder.push_back(key);
                }
            }
        }

        mutable std::mutex m_Mutex;
        std::unordered_map<ShapeKey, JPH::ShapeRefC, ShapeKeyHash> m_Entries;
        std::deque<ShapeKey> m_InsertionOrder;
        size_t m_MaxCachedShapes = 4096;
        u64 m_CacheHits = 0;
        u64 m_CacheMisses = 0;
        u64 m_Evictions = 0;
    };

} // namespace Kite
