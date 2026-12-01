#include <Kite/PluginSDK.hpp>
extern "C" __declspec(dllimport) float* kite_fixture_speed(void*) noexcept;
namespace {
const Kite::SDK::EditorServices* editor = nullptr;
int draws = 0;
void Draw(void*, Kite::SDK::EntityRef, void* component) {
    ++draws;
    editor->Text(editor->User, "Custom plugin mover");
    editor->DragFloat(editor->User, "Speed", kite_fixture_speed(component), 0.1f);
}
}
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    if (!host) return false;
    editor = static_cast<const Kite::SDK::EditorServices*>(host->get_service(host->user_data, Kite::SDK::EditorService, sizeof(Kite::SDK::EditorServices)));
    return editor && editor == KiteEditorHost_GetV1() && editor->Context(editor->User) &&
        editor->RegisterInspector(editor->User, host->owner_id, "custom.plugin/Mover", Draw, nullptr);
}
KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept { editor = nullptr; }
KITE_PLUGIN_EXPORT const void* kite_fixture_editor_context() noexcept { return editor ? editor->Context(editor->User) : nullptr; }
KITE_PLUGIN_EXPORT const void* kite_fixture_editor_runtime_table() noexcept { return KiteRuntimeHost_GetV1(); }
KITE_PLUGIN_EXPORT int kite_fixture_editor_draws() noexcept { return draws; }
