#pragma once

namespace Kite::RHI {
    class RHIDevice;

    // True only when the graphics timestamp pool and its tick scale can also
    // measure durations on the compute queue. Queue time origins may differ.
    bool SupportsComputePassTimestamps(const RHIDevice& device);
}
