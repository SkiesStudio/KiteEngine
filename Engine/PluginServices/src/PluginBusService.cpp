#include "PluginServicesInternal.hpp"
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace Kite::PluginServicesDetail {

namespace {

SDK::PluginBusStatus ValidateBusCall(void* user,
                                     std::uint64_t owner,
                                     PluginServiceSession::State*& outState) {
    outState = nullptr;
    auto* state = static_cast<PluginServiceSession::State*>(user);
    if (!state) return SDK::PluginBusStatus::InactiveScope;
    if (state->Thread != std::this_thread::get_id() || JobSystem::GetActiveTaskDepth() != 0)
        return SDK::PluginBusStatus::WrongThread;
    if (!state->Access(owner)) return SDK::PluginBusStatus::InactiveScope;
    outState = state;
    return SDK::PluginBusStatus::Ok;
}

} // namespace

void ClearOwnerPluginBus(PluginServiceSession::State& state, std::uint64_t owner) {
    std::erase_if(state.PluginBusInterfaces, [owner](const auto& kv) {
        return kv.second.Owner == owner;
    });
    std::erase_if(state.PluginBusSubscriptions, [owner](const PluginBusSubscriptionEntry& sub) {
        return sub.Owner == owner;
    });
}

void InitPluginBusService(PluginServiceSession::State& state) {
    state.PluginBusApi = {};
    state.PluginBusApi.StructSize = sizeof(SDK::PluginBusService);
    state.PluginBusApi.Version = SDK::Version;
    state.PluginBusApi.SdkFingerprint = KITE_PLUGIN_SDK_FINGERPRINT;
    state.PluginBusApi.User = &state;

    state.PluginBusApi.RegisterPluginInterface = [](void* user, std::uint64_t owner,
                                                    const char* interfaceName, const void* vtablePtr,
                                                    std::uint32_t structSize) -> SDK::PluginBusStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateBusCall(user, owner, st); s != SDK::PluginBusStatus::Ok) return s;
        if (!interfaceName || interfaceName[0] == '\0' || !vtablePtr || structSize < sizeof(std::uint32_t) * 2u) {
            return SDK::PluginBusStatus::InvalidArgument;
        }
        auto ctx = st->EnsureOwner(owner);
        if (!ctx || !ctx->Code) return SDK::PluginBusStatus::InactiveScope;

        const std::string key(interfaceName);
        if (const auto it = st->PluginBusInterfaces.find(key); it != st->PluginBusInterfaces.end()) {
            if (it->second.Owner != owner && st->Access(it->second.Owner)) {
                return SDK::PluginBusStatus::AlreadyExists;
            }
        }
        PluginBusInterfaceEntry entry;
        entry.Owner = owner;
        entry.CodeLease = ctx->Code;
        entry.VTablePtr = vtablePtr;
        entry.StructSize = structSize;
        st->PluginBusInterfaces[key] = std::move(entry);
        return SDK::PluginBusStatus::Ok;
    };

    state.PluginBusApi.UnregisterPluginInterface = [](void* user, std::uint64_t owner,
                                                      const char* interfaceName) -> SDK::PluginBusStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateBusCall(user, owner, st); s != SDK::PluginBusStatus::Ok) return s;
        if (!interfaceName || interfaceName[0] == '\0') return SDK::PluginBusStatus::InvalidArgument;
        const auto it = st->PluginBusInterfaces.find(interfaceName);
        if (it == st->PluginBusInterfaces.end()) return SDK::PluginBusStatus::NotFound;
        if (it->second.Owner != owner) return SDK::PluginBusStatus::InactiveScope;
        st->PluginBusInterfaces.erase(it);
        return SDK::PluginBusStatus::Ok;
    };

    state.PluginBusApi.QueryPluginInterface = [](void* user, std::uint64_t owner,
                                                 const char* interfaceName,
                                                 std::uint32_t minStructSize) -> const void* {
        PluginServiceSession::State* st = nullptr;
        if (ValidateBusCall(user, owner, st) != SDK::PluginBusStatus::Ok) return nullptr;
        if (!interfaceName || interfaceName[0] == '\0') return nullptr;
        const auto it = st->PluginBusInterfaces.find(interfaceName);
        if (it == st->PluginBusInterfaces.end()) return nullptr;
        if (!st->Access(it->second.Owner) || !it->second.CodeLease) return nullptr;
        if (it->second.StructSize < minStructSize) return nullptr;
        return it->second.VTablePtr;
    };

    state.PluginBusApi.PublishPluginEvent = [](void* user, std::uint64_t owner,
                                                 std::uint64_t sceneId, const char* topic,
                                                 const void* payloadBytes, std::uint32_t byteSize) -> SDK::PluginBusStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateBusCall(user, owner, st); s != SDK::PluginBusStatus::Ok) return s;
        if (!topic || topic[0] == '\0' || (!payloadBytes && byteSize > 0u)) {
            return SDK::PluginBusStatus::InvalidArgument;
        }

        // Snapshot matching subscribers before dispatch so handlers may safely subscribe/unsubscribe.
        std::vector<PluginBusSubscriptionEntry> dispatchList;
        for (const auto& sub : st->PluginBusSubscriptions) {
            if (sub.Topic == topic) {
                dispatchList.push_back(sub);
            }
        }
        for (const auto& sub : dispatchList) {
            if (!st->Access(sub.Owner) || !sub.CodeLease || !sub.Callback) continue;
            Checked([&] {
                sub.Callback(sub.SubscriberUser, sceneId, topic, payloadBytes, byteSize);
                return true;
            });
        }
        return SDK::PluginBusStatus::Ok;
    };

    state.PluginBusApi.SubscribePluginEvent = [](void* user, std::uint64_t owner,
                                                   const char* topic, SDK::PluginEventCallback callback,
                                                   void* subscriberUser,
                                                   std::uint64_t* outSubscriptionId) -> SDK::PluginBusStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateBusCall(user, owner, st); s != SDK::PluginBusStatus::Ok) return s;
        if (!topic || topic[0] == '\0' || !callback || !outSubscriptionId) {
            return SDK::PluginBusStatus::InvalidArgument;
        }
        auto ctx = st->EnsureOwner(owner);
        if (!ctx || !ctx->Code) return SDK::PluginBusStatus::InactiveScope;

        const std::uint64_t id = st->NextPluginBusSubscriptionId++;
        PluginBusSubscriptionEntry entry;
        entry.SubscriptionId = id;
        entry.Owner = owner;
        entry.CodeLease = ctx->Code;
        entry.Topic = topic;
        entry.Callback = callback;
        entry.SubscriberUser = subscriberUser;
        st->PluginBusSubscriptions.push_back(std::move(entry));
        *outSubscriptionId = id;
        return SDK::PluginBusStatus::Ok;
    };

    state.PluginBusApi.UnsubscribePluginEvent = [](void* user, std::uint64_t owner,
                                                     std::uint64_t subscriptionId) -> SDK::PluginBusStatus {
        PluginServiceSession::State* st = nullptr;
        if (const auto s = ValidateBusCall(user, owner, st); s != SDK::PluginBusStatus::Ok) return s;
        const auto it = std::find_if(st->PluginBusSubscriptions.begin(), st->PluginBusSubscriptions.end(),
            [subscriptionId](const PluginBusSubscriptionEntry& sub) {
                return sub.SubscriptionId == subscriptionId;
            });
        if (it == st->PluginBusSubscriptions.end()) return SDK::PluginBusStatus::NotFound;
        if (it->Owner != owner) return SDK::PluginBusStatus::InactiveScope;
        st->PluginBusSubscriptions.erase(it);
        return SDK::PluginBusStatus::Ok;
    };
}

} // namespace Kite::PluginServicesDetail
