#pragma once
#include <Kite/SDK/CoreTypes.hpp>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace Kite::SDK {
enum class SimulationScaleStatus : std::uint32_t {
    Ok = 0,
    InvalidArgument = 1,
    UnsupportedVersion = 2,
    WrongThread = 3,
    InactiveScope = 4,
    SceneMismatchOrReloaded = 5,
    StaleEntity = 6
};
enum class SimulationTier : std::uint8_t { Full = 0, Near = 1, Far = 2, Dormant = 3 };
enum class SimulationActivityState : std::uint8_t { Active = 0, Throttled = 1, Dormant = 2, Inactive = 3 };
enum class SimulationTierReason : std::uint8_t {
    NoPolicy = 0,
    OptedOut = 1,
    AuthoredPin = 2,
    ProtectedWork = 3,
    NoObserver = 4,
    AuthoredOverride = 5,
    Distance = 6,
    Inactive = 7,
    ExplicitWake = 8
};
struct SimulationScaleQueryResult {
    std::uint32_t StructSize;
    std::uint32_t Version;
    SimulationScaleStatus Status;
    SimulationTier Tier;
    SimulationActivityState ActivityState;
    SimulationTierReason Reason;
    std::uint8_t Reserved;
    std::uint32_t IntervalTicks;
    std::uint32_t MaxDeferralTicks;
    std::int32_t Priority;
    std::uint64_t CommittedTick;
    std::uint64_t SinceTick;
};
struct SimulationScaleService {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* SdkFingerprint;
    void* User;
    SimulationScaleStatus (*QueryEntity)(void* user, std::uint64_t owner, EntityRef entity, SimulationScaleQueryResult* outResult);
    SimulationScaleStatus (*GetPrimaryObserverPosition)(void* user, std::uint64_t owner, std::uint64_t sceneId, float* outPos3, std::uint8_t* outHasObserver);
    SimulationScaleStatus (*SetStreamingResidencyBounds)(void* user, std::uint64_t owner, std::uint64_t sceneId, const float* center3, float activeRadius, float dormantRadius);
    SimulationScaleStatus (*ReportMemoryDomainGauge)(void* user, std::uint64_t owner, const char* domainName, std::uint64_t currentBytes);
};
inline constexpr std::uint32_t kSimulationScaleServiceV1Size =
    static_cast<std::uint32_t>(offsetof(SimulationScaleService, GetPrimaryObserverPosition));
static_assert(std::is_standard_layout_v<SimulationScaleQueryResult> && std::is_trivially_copyable_v<SimulationScaleQueryResult>);
static_assert(std::is_standard_layout_v<SimulationScaleService> && std::is_trivially_copyable_v<SimulationScaleService>);
} // namespace Kite::SDK
