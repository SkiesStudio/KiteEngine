#pragma once

#include <Kite/Profiler.hpp>

#if KITE_ENABLE_PROFILER

#include <string>
#include <string_view>
#include <vector>

namespace Kite::Detail::Profiler {

    std::string EscapeJson(std::string_view input);
    BenchmarkMetricSummary ComputeMetricStats(std::vector<double> values);

} // namespace Kite::Detail::Profiler

#endif
