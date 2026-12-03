#pragma once
#include <Kite/Export.hpp>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    class IEngineSubsystem {
    public:
        virtual ~IEngineSubsystem() = default;
        virtual std::string_view GetName() const = 0;
        virtual bool OnInit() = 0;
        virtual void OnShutdown() = 0;
    };

    /**
     * @brief Deterministic DAG registry managing engine & host subsystem init/teardown order.
     */
    class EngineSubsystemRegistry {
    public:
        KITE_API static EngineSubsystemRegistry& Get();

        EngineSubsystemRegistry(const EngineSubsystemRegistry&) = delete;
        EngineSubsystemRegistry& operator=(const EngineSubsystemRegistry&) = delete;

        KITE_API bool Register(std::shared_ptr<IEngineSubsystem> subsystem,
                               std::vector<std::string> dependencies = {});
        KITE_API bool AddDependency(std::string_view subsystemName, std::string_view dependencyName);
        KITE_API bool Unregister(std::string_view name);
        KITE_API bool IsRegistered(std::string_view name) const;
        KITE_API bool IsInitialized(std::string_view name) const;

        KITE_API std::vector<std::string> ResolveStartupOrder(std::string* outError = nullptr) const;
        KITE_API bool InitAll(std::string* outError = nullptr);
        KITE_API void ShutdownAll();

        KITE_API std::vector<std::string> GetLastShutdownOrder() const;
        KITE_API void ResetForTests();

    private:
        EngineSubsystemRegistry() = default;
        ~EngineSubsystemRegistry() = default;
    };

} // namespace Kite
