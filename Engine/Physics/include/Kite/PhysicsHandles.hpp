#pragma once

#include <Kite/Types.hpp>
#include <cstdint>
#include <functional>

namespace Kite {

    // Jolt-free opaque body handle matching JPH::BodyID's 32-bit index+sequence representation.
    struct PhysicsBodyHandle {
        uint32_t Raw = 0xFFFFFFFFu;

        static constexpr uint32_t InvalidRaw = 0xFFFFFFFFu;

        constexpr PhysicsBodyHandle() noexcept = default;
        constexpr explicit PhysicsBodyHandle(uint32_t raw) noexcept : Raw(raw) {}

        constexpr bool IsValid() const noexcept { return Raw != InvalidRaw; }
        constexpr bool IsInvalid() const noexcept { return Raw == InvalidRaw; }
        constexpr uint32_t GetIndexAndSequenceNumber() const noexcept { return Raw; }
        constexpr explicit operator bool() const noexcept { return IsValid(); }
        constexpr bool operator==(const PhysicsBodyHandle&) const noexcept = default;
    };

    struct PhysicsShapeHandle {
        uint32_t Index = 0xFFFFFFFFu;
        uint32_t Generation = 0;

        constexpr bool IsValid() const noexcept { return Index != 0xFFFFFFFFu && Generation != 0; }
        constexpr bool operator==(const PhysicsShapeHandle&) const noexcept = default;
    };

    struct PhysicsConstraintHandle {
        uint32_t Index = 0xFFFFFFFFu;
        uint32_t Generation = 0;

        constexpr bool IsValid() const noexcept { return Index != 0xFFFFFFFFu && Generation != 0; }
        constexpr bool operator==(const PhysicsConstraintHandle&) const noexcept = default;
    };

    enum class CollisionDetectionMode : uint8_t {
        Discrete = 0,
        LinearCast = 1
    };

    enum class PhysicsCombineMode : uint8_t {
        Average = 0,
        Min = 1,
        Max = 2,
        Multiply = 3
    };

    enum PhysicsDOFFlags : uint8_t {
        DOF_None = 0,
        DOF_TranslationX = 1u << 0,
        DOF_TranslationY = 1u << 1,
        DOF_TranslationZ = 1u << 2,
        DOF_RotationX = 1u << 3,
        DOF_RotationY = 1u << 4,
        DOF_RotationZ = 1u << 5,
        DOF_All = 0x3Fu
    };

} // namespace Kite

namespace std {

    template<>
    struct hash<Kite::PhysicsBodyHandle> {
        size_t operator()(const Kite::PhysicsBodyHandle& handle) const noexcept {
            return hash<uint32_t>{}(handle.Raw);
        }
    };

    template<>
    struct hash<Kite::PhysicsShapeHandle> {
        size_t operator()(const Kite::PhysicsShapeHandle& handle) const noexcept {
            const uint64_t packed = (static_cast<uint64_t>(handle.Generation) << 32) |
                                    static_cast<uint64_t>(handle.Index);
            return hash<uint64_t>{}(packed);
        }
    };

    template<>
    struct hash<Kite::PhysicsConstraintHandle> {
        size_t operator()(const Kite::PhysicsConstraintHandle& handle) const noexcept {
            const uint64_t packed = (static_cast<uint64_t>(handle.Generation) << 32) |
                                    static_cast<uint64_t>(handle.Index);
            return hash<uint64_t>{}(packed);
        }
    };

} // namespace std
