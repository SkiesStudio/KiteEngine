#pragma once
#include <Kite/Export.hpp>
#include <spdlog/fmt/fmt.h>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace Kite {

    enum class LogLevel : uint8_t {
        Trace = 0,
        Info = 1,
        Warn = 2,
        Error = 3,
        Critical = 4,
        Off = 5
    };

    class Log {
    public:
        using LogCallback = std::function<void(LogLevel level, std::string_view loggerName, std::string_view message)>;

        KITE_API static void Init();
        KITE_API static void Shutdown();

        KITE_API static void EmitCore(LogLevel level, std::string_view message);
        KITE_API static void EmitClient(LogLevel level, std::string_view message);

        KITE_API static void SetCoreLevel(LogLevel level);
        KITE_API static void SetClientLevel(LogLevel level);

        KITE_API static uint64_t AddCallbackSink(LogCallback callback);
        KITE_API static void RemoveCallbackSink(uint64_t handle);

        static void LogFormatted(bool isCore, LogLevel level, std::string_view message) {
            if (isCore) {
                EmitCore(level, message);
            } else {
                EmitClient(level, message);
            }
        }

        template<typename T>
        requires (!std::is_convertible_v<T, std::string_view>)
        static void LogFormatted(bool isCore, LogLevel level, const T& value) {
            const std::string formatted = fmt::format("{}", value);
            LogFormatted(isCore, level, std::string_view(formatted));
        }

        template<typename T, typename... Args>
        static void LogFormatted(bool isCore, LogLevel level, std::string_view fmtStr, T&& first, Args&&... rest) {
            const std::string formatted = fmt::format(fmt::runtime(fmtStr), std::forward<T>(first), std::forward<Args>(rest)...);
            LogFormatted(isCore, level, std::string_view(formatted));
        }
    };

}

// Core Log Macros
#define KITE_CORE_TRACE(...)    ::Kite::Log::LogFormatted(true, ::Kite::LogLevel::Trace, __VA_ARGS__)
#define KITE_CORE_INFO(...)     ::Kite::Log::LogFormatted(true, ::Kite::LogLevel::Info, __VA_ARGS__)
#define KITE_CORE_WARN(...)     ::Kite::Log::LogFormatted(true, ::Kite::LogLevel::Warn, __VA_ARGS__)
#define KITE_CORE_ERROR(...)    ::Kite::Log::LogFormatted(true, ::Kite::LogLevel::Error, __VA_ARGS__)
#define KITE_CORE_CRITICAL(...) ::Kite::Log::LogFormatted(true, ::Kite::LogLevel::Critical, __VA_ARGS__)

// Client Log Macros
#define KITE_TRACE(...)         ::Kite::Log::LogFormatted(false, ::Kite::LogLevel::Trace, __VA_ARGS__)
#define KITE_INFO(...)          ::Kite::Log::LogFormatted(false, ::Kite::LogLevel::Info, __VA_ARGS__)
#define KITE_WARN(...)          ::Kite::Log::LogFormatted(false, ::Kite::LogLevel::Warn, __VA_ARGS__)
#define KITE_ERROR(...)         ::Kite::Log::LogFormatted(false, ::Kite::LogLevel::Error, __VA_ARGS__)
#define KITE_CRITICAL(...)      ::Kite::Log::LogFormatted(false, ::Kite::LogLevel::Critical, __VA_ARGS__)

// Assertion Macros
#if defined(_DEBUG) || !defined(NDEBUG)
    #if defined(_MSC_VER)
        #define KITE_DEBUGBREAK() __debugbreak()
    #else
        #include <csignal>
        #define KITE_DEBUGBREAK() raise(SIGTRAP)
    #endif
    #define KITE_CORE_ASSERT(check, ...) { if (!(check)) { KITE_CORE_ERROR("Assertion Failed: {0}", __VA_ARGS__); KITE_DEBUGBREAK(); } }
    #define KITE_ASSERT(check, ...)      { if (!(check)) { KITE_ERROR("Assertion Failed: {0}", __VA_ARGS__); KITE_DEBUGBREAK(); } }
#else
    #define KITE_CORE_ASSERT(check, ...)
    #define KITE_ASSERT(check, ...)
#endif
