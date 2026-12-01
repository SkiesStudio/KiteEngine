#include <Kite/PluginSDK.hpp>
extern "C" __declspec(dllimport) float* kite_@MODULE@_speed(void*) noexcept;
namespace {
const Kite::SDK::EditorServices* editor = nullptr;
void Draw(void*, Kite::SDK::EntityRef, void* value) {
    editor->Text(editor->User, "@PLUGIN_NAME@ Mover");
    if (auto* speed = kite_@MODULE@_speed(value)) editor->DragFloat(editor->User, "Speed", speed, 0.1f);
}
}
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    if (!host) return false;
    editor = static_cast<const Kite::SDK::EditorServices*>(host->get_service(host->user_data, Kite::SDK::EditorService, sizeof(Kite::SDK::EditorServices)));
    return editor && editor == KiteEditorHost_GetV1() && editor->RegisterInspector(editor->User, host->owner_id, "@PLUGIN_ID@/Mover", Draw, nullptr);
}
KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept { editor = nullptr; }
