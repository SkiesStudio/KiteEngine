#pragma once
#include <Axle/Types.hpp>
#include <Axle/UUID.hpp>
#include <Axle/Log.hpp>
#include <glm/vec3.hpp>
#include <functional>
#include <string>
#include <string_view>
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
            if (m_WriteCount >= m_WriteQueue.size()) {
                m_WriteQueue.resize(m_WriteCount + 1u);
            }
            auto& slot = m_WriteQueue[m_WriteCount++];
            slot.Name.assign(event.Name.data(), event.Name.size());
            slot.SenderUUID = event.SenderUUID;
            slot.TargetUUID = event.TargetUUID;
            slot.Payload = std::move(event.Payload);
        }

        void Publish(std::string_view eventName,
                     UUID senderUUID,
                     UUID targetUUID,
                     const SceneEvent::PayloadType& payload = {}) {
            if (eventName.empty()) return;
            if (m_WriteCount >= m_WriteQueue.size()) {
                m_WriteQueue.resize(m_WriteCount + 1u);
            }
            auto& slot = m_WriteQueue[m_WriteCount++];
            slot.Name.assign(eventName.data(), eventName.size());
            slot.SenderUUID = senderUUID;
            slot.TargetUUID = targetUUID;
            slot.Payload = payload;
        }

        uint32_t Drain(uint32_t maxDrainDepth = 4) {
            if (!m_InDrain) {
                struct DrainScope {
                    bool& Flag;
                    ~DrainScope() { Flag = false; }
                } scope{ m_InDrain };
                m_InDrain = true;
                return DrainWithBuffers(maxDrainDepth, m_DrainBatch, m_MatchingIds);
            }
            std::vector<SceneEvent> localBatch;
            std::vector<u64> localMatchingIds;
            return DrainWithBuffers(maxDrainDepth, localBatch, localMatchingIds);
        }

        size_t GetSubscriptionCount() const { return m_Subscriptions.size(); }
        size_t GetPendingEventCount() const { return m_WriteCount; }

        void ClearPendingEvents() {
            for (size_t i = 0; i < m_WriteCount && i < m_WriteQueue.size(); ++i) {
                if (std::holds_alternative<std::string>(m_WriteQueue[i].Payload)) {
                    m_WriteQueue[i].Payload = std::monostate{};
                }
            }
            m_WriteCount = 0;
        }

        void Clear() {
            m_Subscriptions.clear();
            m_WriteQueue.clear();
            m_DrainBatch.clear();
            m_MatchingIds.clear();
            m_WriteCount = 0;
        }

    private:
        uint32_t DrainWithBuffers(uint32_t maxDrainDepth,
                                  std::vector<SceneEvent>& currentBatch,
                                  std::vector<u64>& matchingIds) {
            uint32_t dispatchedCount = 0;
            uint32_t depth = 0;
            while (m_WriteCount > 0 && depth < maxDrainDepth) {
                const size_t batchCount = m_WriteCount;
                m_WriteCount = 0;
                currentBatch.swap(m_WriteQueue);
                ++depth;

                for (size_t i = 0; i < batchCount; ++i) {
                    const auto& event = currentBatch[i];
                    matchingIds.clear();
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
            if (m_WriteCount > 0) {
                AXLE_CORE_WARN("SceneEventBus::Drain hit maxDrainDepth ({0}); {1} queued event(s) deferred",
                               maxDrainDepth, m_WriteCount);
            }
            return dispatchedCount;
        }
        struct Subscription {
            u64 ID = 0;
            std::string EventName;
            UUID OwnerID{ 0 };
            CallbackFn Callback;
        };

        u64 m_NextSubscriptionId = 1;
        std::unordered_map<u64, Subscription> m_Subscriptions;
        std::vector<SceneEvent> m_WriteQueue;
        std::vector<SceneEvent> m_DrainBatch;
        std::vector<u64> m_MatchingIds;
        size_t m_WriteCount = 0;
        bool m_InDrain = false;
    };

}
