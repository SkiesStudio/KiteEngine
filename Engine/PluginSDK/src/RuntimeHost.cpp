#include <Kite/PluginSDK.hpp>
#include <string>
#include <cstring>
#include <thread>

namespace {
Kite::SDK::RuntimeServices RevokedServices() {
    Kite::SDK::RuntimeServices api{};
    api.StructSize = sizeof(api); api.Version = Kite::SDK::Version; api.SdkFingerprint = KITE_PLUGIN_HOST_SDK;
    api.Address = [](void*, std::uint64_t, Kite::SDK::ServiceAddress, std::uint64_t) -> const void* { return nullptr; };
    api.RegisterComponent = [](void*, std::uint64_t, const Kite::SDK::ComponentType*) { return false; };
    api.GetTransform = [](void*, std::uint64_t, Kite::SDK::EntityRef, Kite::SDK::Transform*) { return false; };
    api.SetTransform = [](void*, std::uint64_t, Kite::SDK::EntityRef, const Kite::SDK::Transform*) { return false; };
    api.GetLinearVelocity = [](void*, std::uint64_t, Kite::SDK::EntityRef, float*) { return false; };
    api.SetLinearVelocity = [](void*, std::uint64_t, Kite::SDK::EntityRef, const float*) { return false; };
    api.SetComponent = [](void*, std::uint64_t, Kite::SDK::EntityRef, const char*, const char*, std::uint32_t) { return false; };
    api.GetComponent = [](void*, std::uint64_t, Kite::SDK::EntityRef, const char*) -> void* { return nullptr; };
    api.RemoveComponent = [](void*, std::uint64_t, Kite::SDK::EntityRef, const char*) { return false; };
    api.SubmitJob = [](void*, std::uint64_t, std::uint64_t, void(*)(void*), void(*)(void*), void*, void(*)(void*)) { return false; };
    api.DebugLine = [](void*, std::uint64_t, std::uint64_t, const float*, const float*, const float*) { return false; };
    api.Log = [](void*, std::uint64_t, const char*) {};
    api.BatchGetTransforms = [](void*, std::uint64_t, const Kite::SDK::EntityRef*, Kite::SDK::Transform*, std::uint32_t) -> std::uint32_t { return 0u; };
    api.BatchSetTransforms = [](void*, std::uint64_t, const Kite::SDK::EntityRef*, const Kite::SDK::Transform*, std::uint32_t) -> std::uint32_t { return 0u; };
    api.BatchGetLinearVelocities = [](void*, std::uint64_t, const Kite::SDK::EntityRef*, float*, std::uint32_t) -> std::uint32_t { return 0u; };
    api.SubmitDebugLines = [](void*, std::uint64_t, std::uint64_t, const char*, const Kite::SDK::DebugLineDesc*, std::uint32_t) -> bool { return false; };
    return api;
}
Kite::SDK::RuntimeServices services = RevokedServices();
std::string sdk;
std::thread::id owner;
}
extern "C" const Kite::SDK::RuntimeServices* KiteRuntimeHost_GetV1() noexcept {
    return &services;
}
extern "C" const char* KiteRuntimeHost_SdkFingerprint() noexcept { return KITE_PLUGIN_HOST_SDK; }
extern "C" const char* KiteRuntimeHost_ToolchainFingerprint() noexcept { return KITE_PLUGIN_HOST_TOOLCHAIN; }
extern "C" bool KiteRuntimeHost_BindV1(const Kite::SDK::RuntimeServices* candidate) noexcept {
    if (!candidate || candidate->StructSize != sizeof(services) || candidate->Version != Kite::SDK::Version ||
        !candidate->SdkFingerprint || std::strcmp(candidate->SdkFingerprint, KITE_PLUGIN_HOST_SDK) != 0 || !candidate->User || !candidate->Address ||
        !candidate->RegisterComponent || !candidate->GetTransform || !candidate->SetTransform || !candidate->GetLinearVelocity || !candidate->SetLinearVelocity || !candidate->SetComponent ||
        !candidate->GetComponent || !candidate->RemoveComponent || !candidate->SubmitJob || !candidate->DebugLine || !candidate->Log ||
        !candidate->BatchGetTransforms || !candidate->BatchSetTransforms || !candidate->BatchGetLinearVelocities || !candidate->SubmitDebugLines ||
        services.User) return false;
    try {
        sdk = candidate->SdkFingerprint;
        services = *candidate;
        services.SdkFingerprint = sdk.c_str();
        owner = std::this_thread::get_id();
        return true;
    } catch (...) { return false; }
}
extern "C" bool KiteRuntimeHost_UnbindV1(void* user) noexcept {
    if (!user || services.User != user || owner != std::this_thread::get_id()) return false;
    services = RevokedServices(); sdk.clear(); owner = {};
    return true;
}
