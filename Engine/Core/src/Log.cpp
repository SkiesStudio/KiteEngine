#include <Kite/Log.hpp>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/sinks/base_sink.h>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace Kite {

    namespace {
        spdlog::level::level_enum ToSpdlogLevel(LogLevel level) {
            switch (level) {
                case LogLevel::Trace:    return spdlog::level::trace;
                case LogLevel::Info:     return spdlog::level::info;
                case LogLevel::Warn:     return spdlog::level::warn;
                case LogLevel::Error:    return spdlog::level::err;
                case LogLevel::Critical: return spdlog::level::critical;
                case LogLevel::Off:      return spdlog::level::off;
                default:                 return spdlog::level::info;
            }
        }

        LogLevel FromSpdlogLevel(spdlog::level::level_enum level) {
            switch (level) {
                case spdlog::level::trace:    return LogLevel::Trace;
                case spdlog::level::info:     return LogLevel::Info;
                case spdlog::level::warn:     return LogLevel::Warn;
                case spdlog::level::err:      return LogLevel::Error;
                case spdlog::level::critical: return LogLevel::Critical;
                case spdlog::level::off:      return LogLevel::Off;
                default:                      return LogLevel::Info;
            }
        }

        struct LogState {
            std::mutex Mutex;
            std::shared_ptr<spdlog::logger> CoreLogger;
            std::shared_ptr<spdlog::logger> ClientLogger;
            std::unordered_map<uint64_t, Log::LogCallback> Callbacks;
            uint64_t NextHandle = 1;
            bool Initialized = false;
        };

        LogState& GetLogState() {
            static LogState state;
            return state;
        }

        class CallbackDispatchSink final : public spdlog::sinks::base_sink<std::mutex> {
        protected:
            void sink_it_(const spdlog::details::log_msg& msg) override {
                std::vector<Log::LogCallback> snapshot;
                {
                    auto& state = GetLogState();
                    std::lock_guard<std::mutex> lock(state.Mutex);
                    snapshot.reserve(state.Callbacks.size());
                    for (const auto& [_, cb] : state.Callbacks) {
                        if (cb) {
                            snapshot.push_back(cb);
                        }
                    }
                }
                if (snapshot.empty()) {
                    return;
                }
                const LogLevel level = FromSpdlogLevel(msg.level);
                const std::string_view loggerName(msg.logger_name.data(), msg.logger_name.size());
                const std::string_view payload(msg.payload.data(), msg.payload.size());
                for (const auto& cb : snapshot) {
                    cb(level, loggerName, payload);
                }
            }

            void flush_() override {}
        };

        void EnsureInitializedLocked(LogState& state) {
            if (state.Initialized && state.CoreLogger && state.ClientLogger) {
                return;
            }

            spdlog::set_pattern("%^[%T.%e] [%n] %v%$");

            auto dispatchSink = std::make_shared<CallbackDispatchSink>();

            if (!state.CoreLogger) {
                state.CoreLogger = spdlog::get("KITE");
                if (!state.CoreLogger) {
                    state.CoreLogger = spdlog::stdout_color_mt("KITE");
                }
                state.CoreLogger->set_level(spdlog::level::trace);
                state.CoreLogger->sinks().push_back(dispatchSink);
            }

            if (!state.ClientLogger) {
                state.ClientLogger = spdlog::get("APP");
                if (!state.ClientLogger) {
                    state.ClientLogger = spdlog::stdout_color_mt("APP");
                }
                state.ClientLogger->set_level(spdlog::level::trace);
                state.ClientLogger->sinks().push_back(dispatchSink);
            }

            state.Initialized = true;
        }

        void EmitToLogger(bool isCore, LogLevel level, std::string_view message) {
            std::shared_ptr<spdlog::logger> logger;
            {
                auto& state = GetLogState();
                std::lock_guard<std::mutex> lock(state.Mutex);
                EnsureInitializedLocked(state);
                logger = isCore ? state.CoreLogger : state.ClientLogger;
            }
            if (!logger) {
                return;
            }
            logger->log(ToSpdlogLevel(level), "{}", message);
        }
    }

    void Log::Init() {
        auto& state = GetLogState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        EnsureInitializedLocked(state);
    }

    void Log::Shutdown() {
        auto& state = GetLogState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        state.Callbacks.clear();
        state.CoreLogger.reset();
        state.ClientLogger.reset();
        state.Initialized = false;
        spdlog::drop("KITE");
        spdlog::drop("APP");
    }

    void Log::EmitCore(LogLevel level, std::string_view message) {
        EmitToLogger(true, level, message);
    }

    void Log::EmitClient(LogLevel level, std::string_view message) {
        EmitToLogger(false, level, message);
    }

    void Log::SetCoreLevel(LogLevel level) {
        auto& state = GetLogState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        EnsureInitializedLocked(state);
        if (state.CoreLogger) {
            state.CoreLogger->set_level(ToSpdlogLevel(level));
        }
    }

    void Log::SetClientLevel(LogLevel level) {
        auto& state = GetLogState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        EnsureInitializedLocked(state);
        if (state.ClientLogger) {
            state.ClientLogger->set_level(ToSpdlogLevel(level));
        }
    }

    uint64_t Log::AddCallbackSink(LogCallback callback) {
        if (!callback) {
            return 0;
        }
        auto& state = GetLogState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        EnsureInitializedLocked(state);
        const uint64_t handle = state.NextHandle++;
        state.Callbacks.emplace(handle, std::move(callback));
        return handle;
    }

    void Log::RemoveCallbackSink(uint64_t handle) {
        if (handle == 0) {
            return;
        }
        auto& state = GetLogState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        state.Callbacks.erase(handle);
    }

}
