#include <Kite/PluginSDK.hpp>
#include <KiteWater/NativeWater.hpp>

namespace {

const Kite::SDK::EditorServices* g_EditorSvc = nullptr;
std::uint64_t g_EditorOwner = 0ull;

} // namespace

#if defined(KITE_PLUGIN_DESCRIPTOR) && defined(KITE_PLUGIN_ID) && defined(KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
#endif

KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    try {
        if (!host || host->struct_size != sizeof(*host) ||
            host->abi_version != Kite::PluginRuntime::kPluginAbiVersion || !host->get_service) {
            return false;
        }
        g_EditorSvc = static_cast<const Kite::SDK::EditorServices*>(
            host->get_service(host->user_data, Kite::SDK::EditorService, sizeof(Kite::SDK::EditorServices)));
        if (!g_EditorSvc) return false;
        g_EditorOwner = host->owner_id;
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    g_EditorSvc = nullptr;
    g_EditorOwner = 0ull;
}
