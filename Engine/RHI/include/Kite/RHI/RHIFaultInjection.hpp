#pragma once
#include <Kite/Export.hpp>
#include <NRI.h>
#include <Kite/RHI/RHIStatus.hpp>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>

namespace Kite::RHI {
    // Scoped, owner-thread fault injection at real native operation boundaries.
    // Returning no result executes the native operation normally.
    class ScopedRHIFault final {
    public:
        using Hook = std::function<std::optional<nri::Result>(std::string_view)>;
        explicit ScopedRHIFault(Hook hook) : m_Previous(std::exchange(CurrentHook(), std::move(hook))) {}
        ~ScopedRHIFault() { CurrentHook() = std::move(m_Previous); }
        ScopedRHIFault(const ScopedRHIFault&) = delete;
        ScopedRHIFault& operator=(const ScopedRHIFault&) = delete;
        KITE_API static Hook& CurrentHook();
        template<class F> static nri::Result Invoke(std::string_view operation, F&& nativeCall) {
            nri::Result result = nri::Result::SUCCESS;
            bool injected = false;
            if (!IsRHIOperationAllowed(operation)) {
                result = nri::Result::FAILURE;
                injected = true;
            }
            if (auto& hook = CurrentHook()) {
                if (auto failure = hook(operation); failure && *failure != nri::Result::SUCCESS) {
                    result = *failure;
                    injected = true;
                }
            }
            if (!injected) result = std::forward<F>(nativeCall)();
            ReportRHIFailure(result, operation, ScopedRHIOperation::Resource());
            return result;
        }
    private:
        Hook m_Previous;
    };
}
