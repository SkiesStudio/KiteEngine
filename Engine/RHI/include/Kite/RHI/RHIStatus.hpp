#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <NRI.h>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace Kite::RHI {
    enum class RHIDeviceState { Uninitialized, Ready, SurfaceRebuildRequired, Lost, Stopping };

    struct RHIStateSnapshot {
        RHIDeviceState State = RHIDeviceState::Uninitialized;
        uint64_t StateEpoch = 0;
    };

    struct RHIGPUError {
        nri::Result NativeResult = nri::Result::SUCCESS;
        RHIType Backend = RHIType::None;
        std::string Operation;
        std::string Resource;
        bool SubmissionAmbiguous = false;
        bool TimedOut = false;
        std::string BreadcrumbSummary;
    };

    // Operation scopes attach the caller's resource/pass to a native failure.
    class ScopedRHIOperation final {
    public:
        explicit ScopedRHIOperation(std::string_view resource) : m_Previous(std::exchange(CurrentResource(), resource)) {}
        ~ScopedRHIOperation() { CurrentResource() = m_Previous; }
        ScopedRHIOperation(const ScopedRHIOperation&) = delete;
        ScopedRHIOperation& operator=(const ScopedRHIOperation&) = delete;
        static std::string_view Resource() { return CurrentResource(); }
        KITE_API static std::string_view& CurrentResource();
    private:
        std::string_view m_Previous;
    };

    KITE_API void ReportRHIFailure(nri::Result result, std::string_view operation, std::string_view resource);
    KITE_API bool IsRHIOperationAllowed(std::string_view operation);
}
