#pragma once
#include <Kite/Export.hpp>
#include <cstdint>

namespace Kite::RHI {
    // Process-wide, including startup rollback and asynchronous native callbacks.
    KITE_API uint64_t GetRHIValidationErrorCount() noexcept;
}
