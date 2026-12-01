#include <Kite/PluginSDK.hpp>
#include <thread>
namespace {
Kite::SDK::EditorServices RevokedServices() {
    Kite::SDK::EditorServices api{}; api.StructSize = sizeof(api); api.Version = Kite::SDK::Version;
    api.Context = [](void*) -> const void* { return nullptr; };
    api.RegisterInspector = [](void*, std::uint64_t, const char*, Kite::SDK::InspectorDraw, void*) { return false; };
    api.Text = [](void*, const char*) {};
    api.DragFloat = [](void*, const char*, float*, float) { return false; };
    api.Button = [](void*, const char*) { return false; };
    return api;
}
Kite::SDK::EditorServices services = RevokedServices();
std::thread::id owner;
}
extern "C" const Kite::SDK::EditorServices* KiteEditorHost_GetV1() noexcept { return &services; }
extern "C" const char* KiteEditorHost_SdkFingerprint() noexcept { return KITE_PLUGIN_HOST_SDK; }
extern "C" bool KiteEditorHost_BindV1(const Kite::SDK::EditorServices* candidate) noexcept {
    if (!candidate || candidate->StructSize != sizeof(services) || candidate->Version != Kite::SDK::Version ||
        !candidate->User || !candidate->Context || !candidate->RegisterInspector || !candidate->Text ||
        !candidate->DragFloat || !candidate->Button || services.User) return false;
    if (!KiteRuntimeHost_GetV1()->User) return false;
    services = *candidate; owner = std::this_thread::get_id(); return true;
}
extern "C" bool KiteEditorHost_UnbindV1(void* user) noexcept {
    if (!user || services.User != user || owner != std::this_thread::get_id()) return false;
    services = RevokedServices(); owner = {}; return true;
}
