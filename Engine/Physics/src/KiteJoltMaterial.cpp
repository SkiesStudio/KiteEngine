#include <Kite/KiteJoltMaterial.hpp>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/StreamIn.h>
#include <Jolt/Core/StreamOut.h>
#ifdef JPH_OBJECT_STREAM
#include <Jolt/ObjectStream/TypeDeclarations.h>
#endif

#include <algorithm>
#include <cmath>

namespace Kite::JoltDetail {

    using JPH::uint;
    using JPH::uint64;

    namespace {
        using JoltBasePhysicsMaterial = JPH::PhysicsMaterial;

        JPH::Color DebugColorForTagId(uint32_t tagId, const Kite::PhysicsMaterial& mat) {
            if (tagId == 0u) {
                const uint8_t shade = static_cast<uint8_t>(std::clamp(mat.Friction * 127.0f + 96.0f, 64.0f, 224.0f));
                return JPH::Color(shade, shade, shade, 255);
            }
            const uint8_t r = static_cast<uint8_t>(64u + (tagId & 0x7Fu));
            const uint8_t g = static_cast<uint8_t>(64u + ((tagId >> 8) & 0x7Fu));
            const uint8_t b = static_cast<uint8_t>(64u + ((tagId >> 16) & 0x7Fu));
            return JPH::Color(r, g, b, 255);
        }
    } // namespace

    JPH_IMPLEMENT_SERIALIZABLE_VIRTUAL(KiteJoltMaterial) {
        JPH_ADD_BASE_CLASS(KiteJoltMaterial, JoltBasePhysicsMaterial)

#ifdef JPH_OBJECT_STREAM
        JPH_ADD_ATTRIBUTE(KiteJoltMaterial, mDebugName)
        JPH_ADD_ATTRIBUTE(KiteJoltMaterial, mDebugColor)
        JPH_ADD_ATTRIBUTE(KiteJoltMaterial, mAssetID)
        JPH_ADD_ATTRIBUTE(KiteJoltMaterial, mSurfaceTag)
        JPH_ADD_ATTRIBUTE(KiteJoltMaterial, mSurfaceTagId)
        JPH_ADD_ATTRIBUTE(KiteJoltMaterial, mFriction)
        JPH_ADD_ATTRIBUTE(KiteJoltMaterial, mRestitution)
        JPH_ADD_ATTRIBUTE(KiteJoltMaterial, mDensity)
        JPH_ADD_ATTRIBUTE(KiteJoltMaterial, mFrictionCombineRaw)
        JPH_ADD_ATTRIBUTE(KiteJoltMaterial, mRestitutionCombineRaw)
        JPH_ADD_ATTRIBUTE(KiteJoltMaterial, mIsTrigger)
#endif
    }

    KiteJoltMaterial::KiteJoltMaterial(const Kite::PhysicsMaterial& mat,
                                       uint64_t assetID,
                                       uint32_t resolvedSurfaceTagId,
                                       bool isTrigger)
        : mDebugName(mat.Name.empty() ? (mat.SurfaceTag.empty() ? "Default" : mat.SurfaceTag.c_str()) : mat.Name.c_str())
        , mAssetID(assetID)
        , mSurfaceTag(mat.SurfaceTag.empty() ? "Default" : mat.SurfaceTag.c_str())
        , mSurfaceTagId(resolvedSurfaceTagId != 0u
                            ? resolvedSurfaceTagId
                            : Kite::SurfaceTagRegistry::Get().Register(
                                  std::string_view(mSurfaceTag.data(), mSurfaceTag.size())))
        , mFriction(std::isfinite(mat.Friction) ? std::max(0.0f, mat.Friction) : 0.5f)
        , mRestitution(std::isfinite(mat.Restitution) ? std::clamp(mat.Restitution, 0.0f, 1.0f) : 0.0f)
        , mDensity((std::isfinite(mat.Density) && mat.Density > 0.0f) ? mat.Density : 1000.0f)
        , mFrictionCombineRaw(static_cast<JPH::uint8>(mat.FrictionCombine))
        , mRestitutionCombineRaw(static_cast<JPH::uint8>(mat.RestitutionCombine))
        , mIsTrigger(isTrigger) {
        mDebugColor = DebugColorForTagId(mSurfaceTagId, mat);
    }

    JPH::RefConst<KiteJoltMaterial> KiteJoltMaterial::CreateFrom(const Kite::PhysicsMaterial& mat, uint64_t assetID, bool isTrigger) {
        const uint32_t tagId = Kite::SurfaceTagRegistry::Get().Register(mat.SurfaceTag);
        return new KiteJoltMaterial(mat, assetID, tagId, isTrigger);
    }

    void KiteJoltMaterial::RegisterWithJoltFactory() {
        if (JPH::Factory::sInstance && JPH::Factory::sInstance->Find("KiteJoltMaterial") == nullptr) {
            JPH::Factory::sInstance->Register(JPH_RTTI(KiteJoltMaterial));
        }
    }

    void KiteJoltMaterial::SaveBinaryState(JPH::StreamOut& inStream) const {
        JPH::PhysicsMaterial::SaveBinaryState(inStream);

        inStream.Write(mDebugName);
        inStream.Write(mDebugColor);
        inStream.Write(mAssetID);
        inStream.Write(mSurfaceTag);
        inStream.Write(mSurfaceTagId);
        inStream.Write(mFriction);
        inStream.Write(mRestitution);
        inStream.Write(mDensity);
        inStream.Write(mFrictionCombineRaw);
        inStream.Write(mRestitutionCombineRaw);
        inStream.Write(mIsTrigger);
    }

    void KiteJoltMaterial::RestoreBinaryState(JPH::StreamIn& inStream) {
        JPH::PhysicsMaterial::RestoreBinaryState(inStream);

        inStream.Read(mDebugName);
        inStream.Read(mDebugColor);
        inStream.Read(mAssetID);
        inStream.Read(mSurfaceTag);
        inStream.Read(mSurfaceTagId);
        inStream.Read(mFriction);
        inStream.Read(mRestitution);
        inStream.Read(mDensity);
        inStream.Read(mFrictionCombineRaw);
        inStream.Read(mRestitutionCombineRaw);
        inStream.Read(mIsTrigger);

        if (mSurfaceTagId != 0u && !mSurfaceTag.empty()) {
            Kite::SurfaceTagRegistry::Get().Register(std::string_view(mSurfaceTag.data(), mSurfaceTag.size()));
        }
    }

} // namespace Kite::JoltDetail
