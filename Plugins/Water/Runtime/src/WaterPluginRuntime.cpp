#include <Kite/PluginSDK.hpp>
#include <KiteWater/NativeWater.hpp>

#include <cstring>
#include <string>
#include <string_view>

namespace {

const Kite::SDK::RuntimeServices* g_Services = nullptr;
std::uint64_t g_Owner = 0ull;

template <typename T>
void* CreateWaterComp(void*, Kite::SDK::EntityRef entity, const char* payload, std::uint32_t bytes) {
    auto* comp = new T();
    comp->SceneId = entity.Scene;
    comp->EntityId = entity.Entity;
    if (payload && bytes > 0u) {
        (void)comp->Read(std::string(payload, bytes));
    }
    return comp;
}

template <typename T>
void DestroyWaterComp(void*, void* instance) {
    delete static_cast<T*>(instance);
}

template <typename T>
bool SerializeWaterComp(void*, const void* instance, Kite::SDK::TextSink sink, void* sinkUser) {
    if (!instance || !sink) return false;
    const std::string encoded = static_cast<const T*>(instance)->Write();
    if (encoded.empty()) return false;
    return sink(sinkUser, encoded.data(), static_cast<std::uint32_t>(encoded.size()));
}

template <typename T>
void* CloneWaterComp(void*,
                     const void* instance,
                     Kite::SDK::EntityRef destination,
                     const Kite::SDK::EntityRemap* remaps,
                     std::uint32_t remapCount) {
    if (!instance) return nullptr;
    auto* copy = new T(*static_cast<const T*>(instance));
    copy->SceneId = destination.Scene;
    copy->EntityId = destination.Entity;
    copy->Running = false;
    copy->RemapEntities(remaps, remapCount);
    return copy;
}

template <typename T>
void StartWaterComp(void*, void* instance, Kite::SDK::EntityRef entity) {
    if (auto* comp = static_cast<T*>(instance)) {
        comp->SceneId = entity.Scene;
        comp->EntityId = entity.Entity;
        comp->Running = true;
    }
}

template <typename T>
void StopWaterComp(void*, void* instance, Kite::SDK::EntityRef) {
    if (auto* comp = static_cast<T*>(instance)) {
        comp->Running = false;
    }
}

template <typename T>
bool RegisterWaterComponentType(const char* typeId, bool containsEntityRefs) {
    if (!g_Services || !g_Services->RegisterComponent || g_Owner == 0ull) return false;
    Kite::SDK::ComponentType type{};
    type.StructSize = sizeof(type);
    type.TypeId = typeId;
    type.Schema = 1u;
    type.Required = false;
    type.ContainsEntityReferences = containsEntityRefs;
    type.Create = &CreateWaterComp<T>;
    type.Destroy = &DestroyWaterComp<T>;
    type.Serialize = &SerializeWaterComp<T>;
    type.Clone = &CloneWaterComp<T>;
    type.Start = &StartWaterComp<T>;
    type.Stop = &StopWaterComp<T>;
    return g_Services->RegisterComponent(g_Services->User, g_Owner, &type);
}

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
        g_Services = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        if (!g_Services || g_Services != KiteRuntimeHost_GetV1()) return false;
        g_Owner = host->owner_id;

        return RegisterWaterComponentType<KiteWater::NativeOceanWater>("kite.water/Ocean", false) &&
               RegisterWaterComponentType<KiteWater::NativeLakeWater>("kite.water/Lake", false) &&
               RegisterWaterComponentType<KiteWater::NativeWaterVolume>("kite.water/WaterVolume", false) &&
               RegisterWaterComponentType<KiteWater::NativeBuoyancyComponent>("kite.water/Buoyancy", true) &&
               RegisterWaterComponentType<KiteWater::NativeWakeEmitterComponent>("kite.water/WakeEmitter", true);
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    g_Services = nullptr;
    g_Owner = 0ull;
}
