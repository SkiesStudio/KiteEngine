#pragma once

#include <Kite/PhysicsHandles.hpp>
#include <Kite/PhysicsMaterial.hpp>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/PhysicsMaterial.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace Kite::JoltDetail {

    using JPH::RTTI;
#ifdef JPH_OBJECT_STREAM
    using JPH::EOSDataType;
    using JPH::IObjectStreamIn;
    using JPH::IObjectStreamOut;
#endif

    /**
     * @brief Jolt physics material carrying canonical Kite friction/restitution combine modes and surface tag IDs.
     */
    class KiteJoltMaterial final : public JPH::PhysicsMaterial {
        JPH_DECLARE_SERIALIZABLE_VIRTUAL(JPH_NO_EXPORT, KiteJoltMaterial)

    public:
        KiteJoltMaterial() = default;
        explicit KiteJoltMaterial(const Kite::PhysicsMaterial& mat,
                                  uint64_t assetID = 0,
                                  uint32_t resolvedSurfaceTagId = 0,
                                  bool isTrigger = false);

        static JPH::RefConst<KiteJoltMaterial> CreateFrom(const Kite::PhysicsMaterial& mat,
                                                          uint64_t assetID = 0,
                                                          bool isTrigger = false);
        static void RegisterWithJoltFactory();

        uint64_t GetAssetID() const { return mAssetID; }
        std::string_view GetSurfaceTag() const {
            return std::string_view(mSurfaceTag.data(), mSurfaceTag.size());
        }
        uint32_t GetSurfaceTagId() const { return mSurfaceTagId; }
        float GetFriction() const { return mFriction; }
        float GetRestitution() const { return mRestitution; }
        float GetDensity() const { return mDensity; }
        bool IsTrigger() const { return mIsTrigger; }
        PhysicsCombineMode GetFrictionCombine() const {
            return static_cast<PhysicsCombineMode>(mFrictionCombineRaw);
        }
        PhysicsCombineMode GetRestitutionCombine() const {
            return static_cast<PhysicsCombineMode>(mRestitutionCombineRaw);
        }

        const char* GetDebugName() const override {
            return mDebugName.empty() ? "KiteJoltMaterial" : mDebugName.c_str();
        }
        JPH::Color GetDebugColor() const override { return mDebugColor; }

        void SaveBinaryState(JPH::StreamOut& inStream) const override;

    protected:
        void RestoreBinaryState(JPH::StreamIn& inStream) override;

    private:
        JPH::String mDebugName = "Default";
        JPH::Color mDebugColor = JPH::Color::sGrey;
        JPH::uint64 mAssetID = 0;
        JPH::String mSurfaceTag = "Default";
        JPH::uint32 mSurfaceTagId = 0;
        float mFriction = 0.5f;
        float mRestitution = 0.0f;
        float mDensity = 1000.0f;
        JPH::uint8 mFrictionCombineRaw = static_cast<JPH::uint8>(PhysicsCombineMode::Average);
        JPH::uint8 mRestitutionCombineRaw = static_cast<JPH::uint8>(PhysicsCombineMode::Max);
        bool mIsTrigger = false;
    };

} // namespace Kite::JoltDetail

namespace Kite {
    using JoltDetail::KiteJoltMaterial;
}
