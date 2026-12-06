#pragma once

#include <Kite/PerspectiveCamera.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/UUID.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace Kite {

    enum class CameraAspectMode : uint8_t {
        MatchViewport = 0,
        FixedAspect = 1
    };

    enum class CameraClearMode : uint8_t {
        ClearColorAndDepth = 0,
        ClearDepthOnly = 1,
        DontClear = 2
    };

    enum class CameraBlendCurve : uint8_t {
        Linear = 0,
        SmoothStep = 1,
        EaseInOut = 2
    };

    struct CameraPostProcessOverrides {
        bool OverrideExposure = false;
        float Exposure = 1.0f;
        bool OverrideToneMappingMode = false;
        int ToneMappingMode = 0; // 0: ACES Filmic, 1: Reinhard, 2: Uncharted 2, 3: Linear Bypass, 4: AgX, 5: ACES 2.0
        bool OverrideBloomIntensity = false;
        float BloomIntensity = 0.8f;
        bool OverrideBloomThreshold = false;
        float BloomThreshold = 1.0f;
        bool OverrideBloomTint = false;
        glm::vec3 BloomTint{ 1.0f, 1.0f, 1.0f };
        bool OverrideGamma = false;
        float Gamma = 2.2f;
        bool OverrideWhitePoint = false;
        float WhitePoint = 4.0f;

        void ApplyTo(SceneRenderSettings& settings) const {
            if (OverrideExposure) settings.Exposure = std::clamp(Exposure, 0.01f, 32.0f);
            if (OverrideToneMappingMode) settings.ToneMappingMode = std::clamp(ToneMappingMode, 0, kMaxToneMappingMode);
            if (OverrideBloomIntensity) settings.BloomIntensity = std::clamp(BloomIntensity, 0.0f, 10.0f);
            if (OverrideBloomThreshold) settings.BloomThreshold = std::clamp(BloomThreshold, 0.0f, 32.0f);
            if (OverrideBloomTint) settings.BloomTint = glm::clamp(BloomTint, glm::vec3(0.0f), glm::vec3(8.0f));
            if (OverrideGamma) settings.Gamma = std::clamp(Gamma, 0.5f, 4.0f);
            if (OverrideWhitePoint) settings.WhitePoint = std::clamp(WhitePoint, 0.1f, 64.0f);
        }
    };

    struct CameraComponent {
        CameraProjectionType Projection = CameraProjectionType::Perspective;
        float FOV = 45.0f;
        float OrthoSize = 10.0f;
        float NearClip = 0.1f;
        float FarClip = 1000.0f;
        CameraAspectMode AspectMode = CameraAspectMode::MatchViewport;
        float FixedAspectRatio = 16.0f / 9.0f;
        bool Primary = false;
        int Priority = 0;
        uint32_t CullingMask = 0xFFFFFFFFu;
        glm::vec4 ViewportRect{ 0.0f, 0.0f, 1.0f, 1.0f };
        CameraClearMode ClearMode = CameraClearMode::ClearColorAndDepth;
        std::string TargetTextureId;
        uint32_t TargetTextureWidth = 512;
        uint32_t TargetTextureHeight = 512;
        float BlendTime = 0.5f;
        CameraBlendCurve BlendCurve = CameraBlendCurve::SmoothStep;
        bool OverridePostProcess = false;
        CameraPostProcessOverrides PostProcess;

        CameraComponent() = default;
        CameraComponent(float fov, float nearClip = 0.1f, float farClip = 1000.0f, bool primary = false)
            : FOV(fov), NearClip(nearClip), FarClip(farClip), Primary(primary) {}

        float ResolveAspectRatio(float viewportAspect) const {
            if (AspectMode == CameraAspectMode::FixedAspect && std::isfinite(FixedAspectRatio) && FixedAspectRatio > 0.01f) {
                return std::clamp(FixedAspectRatio, 0.05f, 20.0f);
            }
            return (std::isfinite(viewportAspect) && viewportAspect > 0.01f) ? viewportAspect : (16.0f / 9.0f);
        }

        void ApplyToCamera(PerspectiveCamera& camera, float viewportAspect) const {
            const float aspect = ResolveAspectRatio(viewportAspect);
            const float safeNear = std::isfinite(NearClip) ? std::max(0.001f, NearClip) : 0.1f;
            const float safeFar = std::isfinite(FarClip) ? std::max(safeNear + 0.01f, FarClip) : 1000.0f;
            if (Projection == CameraProjectionType::Orthographic) {
                const float safeOrtho = std::isfinite(OrthoSize) ? std::clamp(OrthoSize, 0.05f, 10000.0f) : 10.0f;
                camera.SetOrthographic(safeOrtho, aspect, safeNear, safeFar);
            } else {
                const float safeFov = std::isfinite(FOV) ? std::clamp(FOV, 5.0f, 165.0f) : 45.0f;
                camera.SetPerspective(safeFov, aspect, safeNear, safeFar);
            }
        }

        void ApplyPostProcessOverrides(SceneRenderSettings& settings) const {
            if (OverridePostProcess) {
                PostProcess.ApplyTo(settings);
            }
        }

        static ViewClearMode ToViewClearMode(CameraClearMode mode) {
            switch (mode) {
                case CameraClearMode::ClearDepthOnly: return ViewClearMode::ClearDepthOnly;
                case CameraClearMode::DontClear:      return ViewClearMode::DontClear;
                case CameraClearMode::ClearColorAndDepth:
                default:                              return ViewClearMode::ClearColorAndDepth;
            }
        }
    };

    struct SpringArmComponent {
        float TargetLength = 5.0f;
        float MinLength = 0.5f;
        float ProbeRadius = 0.25f;
        glm::vec3 TargetOffset{ 0.0f, 1.2f, 0.0f };
        glm::vec3 SocketOffset{ 0.0f, 0.0f, 0.0f };
        float PositionLagSpeed = 12.0f;
        float RotationLagSpeed = 16.0f;
        uint32_t CollisionLayerMask = 0xFFFFFFFFu;
        bool DoCollisionTest = true;
        bool UsePawnControlRotation = true;
        bool InheritPitch = true;
        bool InheritYaw = true;
        bool InheritRoll = false;
        float ExtendRate = 4.0f;

        // Transient runtime state (reset on copy & play start/stop)
        float EffectiveLength = 5.0f;
        glm::vec3 SmoothedWorldOrigin{ 0.0f };
        glm::quat SmoothedWorldRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
        bool HasSmoothedState = false;
    };

    struct CameraFollowComponent {
        UUID FollowTarget{ 0 };
        UUID LookAtTarget{ 0 };
        glm::vec3 Offset{ 0.0f, 3.0f, 8.0f };
        glm::vec3 LookAtOffset{ 0.0f, 1.0f, 0.0f };
        glm::vec3 DeadzoneExtents{ 0.0f };
        float FollowDamping = 8.0f;
        float LookAtDamping = 10.0f;
        bool OffsetInTargetSpace = false;

        // Transient runtime state
        glm::vec3 CurrentFocusPoint{ 0.0f };
        bool HasFocusState = false;
    };

    struct CameraShakeComponent {
        float Trauma = 0.0f;
        float DecayRate = 1.5f;
        float Frequency = 18.0f;
        float MaxTranslation = 0.15f;
        float MaxRotationDeg = 2.5f;
        float MaxFovDelta = 0.0f;

        // Transient runtime state
        float Phase = 0.0f;
        glm::vec3 CurrentOffset{ 0.0f };
        glm::vec3 CurrentRotationDeg{ 0.0f };
        float CurrentFovDelta = 0.0f;

        void AddTrauma(float amount) {
            if (std::isfinite(amount) && amount > 0.0f) {
                Trauma = std::clamp(Trauma + amount, 0.0f, 1.0f);
            }
        }
    };

} // namespace Kite
