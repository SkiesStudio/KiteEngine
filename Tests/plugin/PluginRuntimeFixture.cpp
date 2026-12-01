#include <cstddef>
#include <thread>

#include <Kite/PluginABI.hpp>
using HostApi = Kite::PluginRuntime::PluginHostApi;
using Descriptor = Kite::PluginRuntime::PluginDescriptor;
namespace {
int* g_resource = nullptr;
std::thread::id* g_stopThread = nullptr;
void Destroy(void* resource) { delete static_cast<int*>(resource); g_resource = nullptr; }
}

#if defined(_WIN32)
#define KITE_EXPORT extern "C" __declspec(dllexport)
#else
#define KITE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

KITE_EXPORT const Descriptor* kite_plugin_get_descriptor() {
    static const Descriptor descriptor{sizeof(Descriptor), Kite::PluginRuntime::kPluginAbiVersion,
        "fixture.counter", "fixture.counter", KITE_PLUGIN_BUILD_CONFIGURATION, "fixture-sdk", "fixture-toolchain"};
    return &descriptor;
}

KITE_EXPORT bool kite_plugin_start(const HostApi* host) {
#if defined(KITE_FIXTURE_FAIL)
    if (!host->register_resource(host->user_data, "fixture.before-failure", new int(7), Destroy)) return false;
    return false;
#else
    g_resource = new int(42);
    return host->register_resource(host->user_data, "fixture.counter", g_resource, Destroy);
#endif
}

KITE_EXPORT void kite_fixture_observe_stop(std::thread::id* output) { g_stopThread = output; }
KITE_EXPORT void kite_fixture_render_work(void* user, void (*emit)(void*, unsigned)) { emit(user, 0xC1106001u); }
KITE_EXPORT void kite_plugin_stop() { if (g_stopThread) *g_stopThread = std::this_thread::get_id(); }

