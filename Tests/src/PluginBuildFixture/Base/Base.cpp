#include <Kite/PluginSDK.hpp>
#include "Value.hpp"
#include <string>
namespace {
void* Create(void*, Kite::SDK::EntityRef, const char* text, std::uint32_t count) { return new FixtureBase{count ? std::stoi(std::string(text, count)) : 0, false}; }
void Destroy(void*, void* value) { delete static_cast<FixtureBase*>(value); }
bool Serialize(void*, const void* value, Kite::SDK::TextSink sink, void* user) {
    const auto text = std::to_string(static_cast<const FixtureBase*>(value)->Value); return sink(user, text.data(), static_cast<std::uint32_t>(text.size()));
}
void* Clone(void*, const void* value, Kite::SDK::EntityRef, const Kite::SDK::EntityRemap*, std::uint32_t) { return new FixtureBase{static_cast<const FixtureBase*>(value)->Value, false}; }
void Start(void*, void* value, Kite::SDK::EntityRef) { static_cast<FixtureBase*>(value)->Started = true; }
void Stop(void*, void* value, Kite::SDK::EntityRef) { static_cast<FixtureBase*>(value)->Started = false; }
void Update(void*, void* value, Kite::SDK::EntityRef, Kite::SDK::Phase phase, float) { if (phase == Kite::SDK::Phase::FixedControls) ++static_cast<FixtureBase*>(value)->Value; }
}
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    const auto* services = static_cast<const Kite::SDK::RuntimeServices*>(host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
    const Kite::SDK::ComponentType type{sizeof(type), "custom.plugin/ZBase", 1, true, false, nullptr, nullptr, Create, Destroy, Serialize, Clone, Start, Stop, Update};
    return services && services->RegisterComponent(services->User, host->owner_id, &type);
}
KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {}
KITE_PLUGIN_EXPORT const void* kite_fixture_base_runtime_table() noexcept { return KiteRuntimeHost_GetV1(); }
