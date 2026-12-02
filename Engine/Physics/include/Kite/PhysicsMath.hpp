#pragma once
#include <Kite/Types.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <Jolt/Jolt.h>
#include <Jolt/Math/Vec3.h>
#include <Jolt/Math/Quat.h>
#include <Jolt/Math/Mat44.h>
#include <Jolt/Math/Real.h>

namespace Kite {

    // Converts GLM 3D vector to Jolt Vec3 (local coordinates, extents, velocities, impulses)
    inline JPH::Vec3 ToJoltVec3(const glm::vec3& v) {
        return JPH::Vec3(v.x, v.y, v.z);
    }

    // Backward-compatible alias for Jolt Vec3 conversions
    inline JPH::Vec3 ToJolt(const glm::vec3& v) {
        return ToJoltVec3(v);
    }

    // Converts GLM 3D vector to Jolt RVec3 (world-space coordinates; DVec3 when JPH_DOUBLE_PRECISION is enabled)
    inline JPH::RVec3 ToJoltRVec3(const glm::vec3& v) {
        return JPH::RVec3(static_cast<JPH::Real>(v.x), static_cast<JPH::Real>(v.y), static_cast<JPH::Real>(v.z));
    }

    inline JPH::RVec3 ToJoltRVec3(const glm::dvec3& v) {
        return JPH::RVec3(static_cast<JPH::Real>(v.x), static_cast<JPH::Real>(v.y), static_cast<JPH::Real>(v.z));
    }

    // Converts GLM Quaternion to Jolt Quat (GLM order: w, x, y, z -> Jolt: x, y, z, w)
    inline JPH::Quat ToJolt(const glm::quat& q) {
        float len2 = q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z;
        if (len2 > 1e-6f && std::abs(len2 - 1.0f) > 1e-4f) {
            float invLen = 1.0f / std::sqrt(len2);
            return JPH::Quat(q.x * invLen, q.y * invLen, q.z * invLen, q.w * invLen);
        }
        return JPH::Quat(q.x, q.y, q.z, q.w);
    }

    // Converts Jolt Vec3 to GLM 3D vector
    inline glm::vec3 ToGlm(const JPH::Vec3& v) {
        return glm::vec3(static_cast<f32>(v.GetX()), static_cast<f32>(v.GetY()), static_cast<f32>(v.GetZ()));
    }

#if defined(JPH_DOUBLE_PRECISION)
    // Converts Jolt DVec3 (double-precision RVec3) to single-precision GLM 3D vector
    inline glm::vec3 ToGlm(JPH::DVec3Arg v) {
        return glm::vec3(static_cast<f32>(v.GetX()), static_cast<f32>(v.GetY()), static_cast<f32>(v.GetZ()));
    }
#endif

    // Converts Jolt RVec3 (Vec3 or DVec3) to 64-bit GLM vector
    inline glm::dvec3 ToGlmDVec3(JPH::RVec3Arg v) {
        return glm::dvec3(static_cast<f64>(v.GetX()), static_cast<f64>(v.GetY()), static_cast<f64>(v.GetZ()));
    }

    // Converts Jolt Quat to GLM Quaternion (Jolt order: x, y, z, w -> GLM: w, x, y, z)
    inline glm::quat ToGlm(const JPH::Quat& q) {
        return glm::quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ());
    }

#if defined(JPH_DOUBLE_PRECISION)
    inline glm::mat4 ToGlm(const JPH::Mat44& m);

    // Converts Jolt DMat44 (double-precision RMat44) to single-precision GLM 4x4 matrix
    inline glm::mat4 ToGlm(const JPH::DMat44& m) {
        return ToGlm(m.ToMat44());
    }
#endif

    // Converts Jolt 4x4 matrix to GLM 4x4 matrix (column-major)
    inline glm::mat4 ToGlm(const JPH::Mat44& m) {
        glm::mat4 result;
        for (i32 col = 0; col < 4; ++col) {
            const JPH::Vec4 c = m.GetColumn4(col);
            result[col] = glm::vec4(c.GetX(), c.GetY(), c.GetZ(), c.GetW());
        }
        return result;
    }

}
