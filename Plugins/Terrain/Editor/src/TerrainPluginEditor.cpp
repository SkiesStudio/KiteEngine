#include <Kite/PluginSDK.hpp>
#include <cstdint>
#if defined(_WIN32)
#define MODULE_IMPORT extern "C" __declspec(dllimport)
#else
#define MODULE_IMPORT extern "C"
#endif
MODULE_IMPORT float* kite_terrain_elevation(void*) noexcept;
MODULE_IMPORT float* kite_terrain_spacing(void*) noexcept;
namespace {
const Kite::SDK::EditorServices* editor=nullptr;
void Draw(void*,Kite::SDK::EntityRef,void* value) {
    if(!editor||!value) return;
    editor->Text(editor->User,"Terrain authored heightfield and line preview");
    editor->DragFloat(editor->User,"Elevation",kite_terrain_elevation(value),0.1f);
    editor->DragFloat(editor->User,"Grid spacing",kite_terrain_spacing(value),0.05f);
}
}
#if defined(KITE_PLUGIN_DESCRIPTOR) && defined(KITE_PLUGIN_ID) && defined(KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID,KITE_PLUGIN_MODULE_NAME)
#endif
KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    try {
        if(!host||host->struct_size!=sizeof(*host)||host->abi_version!=Kite::PluginRuntime::kPluginAbiVersion||!host->get_service) return false;
        editor=static_cast<const Kite::SDK::EditorServices*>(host->get_service(host->user_data,Kite::SDK::EditorService,sizeof(Kite::SDK::EditorServices)));
        return editor&&editor==KiteEditorHost_GetV1()&&editor->RegisterInspector(editor->User,host->owner_id,"kite.terrain/Terrain",Draw,nullptr);
    } catch(...) { return false; }
}
KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept { editor=nullptr; }
