#pragma once
#include <Kite/PluginABI.hpp>
#include <Kite/PluginSDK.hpp>
#include <KiteSpline/SplineComponent.hpp>
#include <cstdint>

namespace KiteSpline {

inline constexpr const char* kSplinePluginId = "kite.spline";
inline constexpr const char* kSplineTypeId = "kite.spline/Spline";
inline constexpr std::uint32_t kSplineSchemaVersion = 1;

} // namespace KiteSpline
