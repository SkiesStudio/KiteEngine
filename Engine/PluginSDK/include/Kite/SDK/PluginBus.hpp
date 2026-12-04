#pragma once
#include <Kite/SDK/CoreTypes.hpp>
#include <cstdint>
#include <type_traits>

namespace Kite::SDK {

enum class PluginBusStatus : std::uint32_t {
    Ok = 0,
    InvalidArgument = 1,
    UnsupportedVersion = 2,
    WrongThread = 3,
    InactiveScope = 4,
    NotFound = 5,
    AlreadyExists = 6
};

using PluginEventCallback = void (*)(void* subscriberUser,
                                     std::uint64_t sceneId,
                                     const char* topic,
                                     const void* payloadBytes,
                                     std::uint32_t byteSize);

struct PluginBusService {
    std::uint32_t StructSize;
    std::uint32_t Version;
    const char* SdkFingerprint;
    void* User;
    PluginBusStatus (*RegisterPluginInterface)(void* user, std::uint64_t owner,
        const char* interfaceName, const void* vtablePtr, std::uint32_t structSize);
    PluginBusStatus (*UnregisterPluginInterface)(void* user, std::uint64_t owner,
        const char* interfaceName);
    const void* (*QueryPluginInterface)(void* user, std::uint64_t owner,
        const char* interfaceName, std::uint32_t minStructSize);
    PluginBusStatus (*PublishPluginEvent)(void* user, std::uint64_t owner,
        std::uint64_t sceneId, const char* topic, const void* payloadBytes, std::uint32_t byteSize);
    PluginBusStatus (*SubscribePluginEvent)(void* user, std::uint64_t owner,
        const char* topic, PluginEventCallback callback, void* subscriberUser, std::uint64_t* outSubscriptionId);
    PluginBusStatus (*UnsubscribePluginEvent)(void* user, std::uint64_t owner,
        std::uint64_t subscriptionId);
};
static_assert(std::is_standard_layout_v<PluginBusService> &&
              std::is_trivially_copyable_v<PluginBusService>);

} // namespace Kite::SDK
