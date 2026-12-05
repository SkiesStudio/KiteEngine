#pragma once
#include <Kite/Export.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include <Kite/PluginABI.hpp>
#include <Kite/PluginArtifact.hpp>

namespace Kite::PluginRuntime {

struct LoadRequest {
    std::filesystem::path ModulePath;
    std::filesystem::path ReceiptPath;
    std::filesystem::path PluginRoot;
    Plugin::ArtifactIdentity Expected;
    void* ServiceUser = nullptr;
    const void* (*GetService)(void*, std::uint64_t owner, std::uint32_t service_id, std::uint32_t minimum_size) = nullptr;
    std::shared_ptr<void> ServiceLifetime;
    void (*OwnerInitialized)(void*, std::uint64_t owner, bool succeeded) = nullptr;
};

struct StaticModule {
    GetDescriptorFn Descriptor = nullptr;
    StartFn Start = nullptr;
    StopFn Stop = nullptr;
};

class RegistrationRegistry final {
public:
    using Owner = std::uint64_t;
    struct State;

    KITE_API RegistrationRegistry();
    RegistrationRegistry(const RegistrationRegistry&) = delete;
    RegistrationRegistry& operator=(const RegistrationRegistry&) = delete;
    KITE_API ~RegistrationRegistry();

    KITE_API Owner BeginOwner();
    KITE_API bool Register(Owner owner, const char* resource_id, void* resource,
                  void (*destroy)(void*));
    KITE_API void Rollback(Owner owner) noexcept;
    KITE_API bool Has(const std::string& resource_id) const;
    KITE_API std::size_t Size() const noexcept;
    KITE_API std::shared_ptr<void> GetOwnerLease(Owner owner) const;
    KITE_API bool IsOwnerActive(Owner owner) const;
    KITE_API static bool OwnerIsActive(const std::shared_ptr<State>& state, Owner owner);
    KITE_API static std::shared_ptr<void> LeaseFor(const std::shared_ptr<State>& state, Owner owner);
    KITE_API static std::string PluginIdFor(const std::shared_ptr<State>& state, Owner owner);
    KITE_API static std::filesystem::path PluginRootFor(const std::shared_ptr<State>& state, Owner owner);
    KITE_API static bool RegisterFor(const std::shared_ptr<State>& state, Owner owner, const char* id, void* resource, void (*destroy)(void*));

    std::shared_ptr<State> GetState() const noexcept { return m_State; }

private:
    std::shared_ptr<State> m_State;
    friend class NativePlugin;
};

class NativePlugin final {
public:
    NativePlugin() = default;
    NativePlugin(const NativePlugin&) = delete;
    NativePlugin& operator=(const NativePlugin&) = delete;
    KITE_API ~NativePlugin();

    KITE_API bool Load(const LoadRequest& request, RegistrationRegistry& registry, std::string& diagnostic);
    KITE_API bool LoadStatic(const LoadRequest& request, const StaticModule& module,
                    RegistrationRegistry& registry, std::string& diagnostic);
    KITE_API void Stop() noexcept;
    KITE_API bool AbortStartup() noexcept;
    // Pump on the session owner thread each frame and before host shutdown.
    // Worker releases never invoke plugin teardown or the native loader.
    KITE_API static void CollectRetiredModules() noexcept;
    KITE_API bool IsActive() const noexcept;
    const std::string& ModuleId() const noexcept { return m_ModuleId; }
    std::shared_ptr<void> GetCodeLease() const { return m_Module; }
    KITE_API const PluginHostApi* GetHostApi() const noexcept;

private:
    KITE_API bool LoadImpl(const LoadRequest&, const StaticModule*, RegistrationRegistry&, std::string&);
    struct ModuleState;
    std::shared_ptr<ModuleState> m_Module;
    std::string m_ModuleId;
    bool m_Active = false;
};

} // namespace Kite::PluginRuntime

