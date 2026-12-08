#pragma once
#include <Kite/Export.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <cstdint>
#include <string>
namespace Kite {
    enum class GIFrameStatus : uint8_t { Disabled, Experimental, Fallback };
    enum class GIFallback : uint8_t { None, IBL, AmbientDiffuse };
    struct GIFrame {
        GIFrameStatus Status = GIFrameStatus::Disabled;
        GIFallback Fallback = GIFallback::IBL;
        bool UpdateScheduled = false, IrradianceAvailable = false, VisibilityAvailable = false, SamplingEnabled = false;
        uint64_t SceneRevision = 0;
        glm::ivec3 GridDimensions{ 0 };
        glm::vec3 GridSpacing{ 0.0f }, GridOrigin{ 0.0f };
        float EnergyMultiplier = 0.0f;
        uint32_t ProbeCount = 0;
        uint32_t ProbesPerCascade = 0;
        uint32_t CascadeCount = 1u;
        uint32_t RaysPerProbe = 128u;
        float CascadeSpacingScale = 3.0f;
        bool FollowCamera = true;
        float CascadeBlendFraction = 0.15f;
        bool EnableProbeRelocation = true;
        bool EnableProbeClassification = true;
        float RelocationMinFrontfaceDist = 0.25f;
        float RelocationMaxOffsetFraction = 0.45f;
        bool UseCoarseLODCapture = true;
        DDGIBackendMode RequestedBackend = DDGIBackendMode::RasterCapture;
        DDGIBackendMode EffectiveBackend = DDGIBackendMode::RasterCapture;
        uint32_t MaxProbesPerFrame = 0;
        uint32_t UpdatedProbeCount = 0;
        uint32_t ProbeCursor = 0;
        uint32_t ActiveProbeCount = 0;
        uint32_t RelocatedProbeCount = 0;
        uint32_t InactiveProbeCount = 0;
        uint32_t PendingDirtyCount = 0;
        uint64_t AtlasBytes = 0;
        float UpdateFraction = 0.25f;
        float Hysteresis = 0.90f;
        float ViewBias = 0.15f;
        float NormalBias = 0.08f;
        std::string Diagnostic;
    };
    class GIService {
    public:
        KITE_API GIFrame Prepare(const RenderWorld&, const SceneRenderSettings&, bool computeSupported, uint64_t sceneRevision, bool rtRayQuerySupported = false) const;
    };
}
