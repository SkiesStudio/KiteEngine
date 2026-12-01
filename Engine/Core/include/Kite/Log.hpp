#pragma once
#include <memory>
#include <spdlog/spdlog.h>

namespace Kite {

    class Log {
    public:
        static void Init();

        static std::shared_ptr<spdlog::logger>& GetCoreLogger();
        static std::shared_ptr<spdlog::logger>& GetClientLogger();

        static void AddSink(const spdlog::sink_ptr& sink);

    private:
        static std::shared_ptr<spdlog::logger> s_CoreLogger;
        static std::shared_ptr<spdlog::logger> s_ClientLogger;
    };

}

// Core Log Macros
#define KITE_CORE_TRACE(...)    ::Kite::Log::GetCoreLogger()->trace(__VA_ARGS__)
#define KITE_CORE_INFO(...)     ::Kite::Log::GetCoreLogger()->info(__VA_ARGS__)
#define KITE_CORE_WARN(...)     ::Kite::Log::GetCoreLogger()->warn(__VA_ARGS__)
#define KITE_CORE_ERROR(...)    ::Kite::Log::GetCoreLogger()->error(__VA_ARGS__)
#define KITE_CORE_CRITICAL(...) ::Kite::Log::GetCoreLogger()->critical(__VA_ARGS__)

// Client Log Macros
#define KITE_TRACE(...)         ::Kite::Log::GetClientLogger()->trace(__VA_ARGS__)
#define KITE_INFO(...)          ::Kite::Log::GetClientLogger()->info(__VA_ARGS__)
#define KITE_WARN(...)          ::Kite::Log::GetClientLogger()->warn(__VA_ARGS__)
#define KITE_ERROR(...)         ::Kite::Log::GetClientLogger()->error(__VA_ARGS__)
#define KITE_CRITICAL(...)      ::Kite::Log::GetClientLogger()->critical(__VA_ARGS__)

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