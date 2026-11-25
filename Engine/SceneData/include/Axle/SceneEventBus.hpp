#pragma once
#include <Axle/Types.hpp>
#include <Axle/UUID.hpp>
#include <Axle/Log.hpp>
#include <glm/vec3.hpp>
#include <functional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace Axle {

    struct SceneEvent {
        using PayloadType = std::variant<std::monostate, i64, double, bool, glm::vec3, std::string, UUID>;

        std::string Name;
        UUID SenderUUID{ 0 };
        UUID TargetUUID{ 0 };
        PayloadType Payload{};
    };

    class SceneEventBus {
    public:
        using CallbackFn = std::function<void(const SceneEvent&)>;

        u64 Subscribe(std::string eventName, UUID ownerId, CallbackFn callback) {
            if (eventName.empty() || !callback) return 0;
            const u64 id = m_NextSubscriptionId++;
            m_Subscriptions.emplace(id, Subscription{
                id,
                std::move(eventName),
                ownerId,
                std::move(callback)
            });
            return id;
        }

        bool Unsubscribe(u64 subscriptionId) {
            if (subscriptionId == 0) return false;
            return m_Subscriptions.erase(subscriptionId) > 0;
        }

        void UnsubscribeByOwner(UUID ownerId) {
            if (static_cast<u64>(ownerId) == 0) return;
            for (auto it = m_Subscriptions.begin(); it != m_Subscriptions.end();) {
                if (it->second.OwnerID == ownerId) {
                    it = m_Subscriptions.erase(it);
                } else {
                    ++it;
                }
            }
        }

        void Publish(SceneEvent event) {
            if (event.Name.empty()) return;
            m_WriteQueue.push_back(std::move(event));
        }

        uint32_t Drain(uint32_t maxDrainDepth = 4) {
            uint32_t dispatchedCount = 0;
            uint32_t depth = 0;
            while (!m_WriteQueue.empty() && depth < maxDrainDepth) {
                std::vector<SceneEvent> currentBatch;
                currentBatch.swap(m_WriteQueue);
                ++depth;

                for (const auto& event : currentBatch) {
                    std::vector<u64> matchingIds;
                    matchingIds.reserve(m_Subscriptions.size());
                    for (const auto& [subId, sub] : m_Subscriptions) {
                        if (sub.EventName == event.Name) {
                            matchingIds.push_back(subId);
                        }
                    }
                    for (const u64 subId : matchingIds) {
                        auto it = m_Subscriptions.find(subId);
                        if (it == m_Subscriptions.end() || !it->second.Callback) continue;
                        CallbackFn cb = it->second.Callback;
                        cb(event);
                        ++dispatchedCount;
                    }
                }
            }
            if (!m_WriteQueue.empty()) {
                AXLE_CORE_WARN("SceneEventBus::Drain hit maxDrainDepth ({0}); {1} queued event(s) deferred",
                               maxDrainDepth, m_WriteQueue.size());
            }
            return dispatchedCount;
        }

        size_t GetSubscriptionCount() const { return m_Subscriptions.size(); }
        size_t GetPendingEventCount() const { return m_WriteQueue.size(); }

        void ClearPendingEvents() { m_WriteQueue.clear(); }

        void Clear() {
            m_Subscriptions.clear();
            m_WriteQueue.clear();
        }

    private:
        struct Subscription {
            u64 ID = 0;
            std::string EventName;
            UUID OwnerID{ 0 };
            CallbackFn Callback;
        };

        u64 m_NextSubscriptionId = 1;
        std::unordered_map<u64, Subscription> m_Subscriptions;
        std::vector<SceneEvent> m_WriteQueue;
    };

}
