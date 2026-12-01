#pragma once
#include <Kite/Types.hpp>
#include <Kite/PhysicsMath.hpp>
#include <Jolt/Jolt.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyID.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <glm/glm.hpp>
#include <algorithm>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite {

    enum class PhysicsContactEventType : u8 {
        Enter = 0,
        Stay = 1,
        Exit = 2
    };

    struct PhysicsContactEvent {
        JPH::BodyID BodyA;
        JPH::BodyID BodyB;
        u64 UserDataA = 0;
        u64 UserDataB = 0;
        glm::vec3 ContactPoint{ 0.0f };
        glm::vec3 ContactNormal{ 0.0f, 1.0f, 0.0f };
        float Impulse = 0.0f;
        bool IsTrigger = false;
        PhysicsContactEventType Type = PhysicsContactEventType::Enter;
    };

    /**
     * @brief Thread-safe Jolt contact & trigger collector drained on the owner thread in PostStepSync.
     *
     * Jolt worker callbacks only record lightweight POD structs under a narrow mutex
     * and never lock BodyInterface or mutate EnTT/Scene state off-thread.
     */
    class PhysicsContactCollector final : public JPH::ContactListener {
    public:
        void OnContactAdded(const JPH::Body& inBody1,
                            const JPH::Body& inBody2,
                            const JPH::ContactManifold& inManifold,
                            JPH::ContactSettings& /*ioSettings*/) override {
            RecordJoltContact(inBody1, inBody2, inManifold, false);
        }

        void OnContactPersisted(const JPH::Body& inBody1,
                                const JPH::Body& inBody2,
                                const JPH::ContactManifold& inManifold,
                                JPH::ContactSettings& /*ioSettings*/) override {
            RecordJoltContact(inBody1, inBody2, inManifold, true);
        }

        void OnContactRemoved(const JPH::SubShapeIDPair& inSubShapePair) override {
            const PairKey key = MakePairKey(inSubShapePair.GetBody1ID(), inSubShapePair.GetBody2ID());
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_PendingJoltRemovals.push_back(key);
        }

        void PushCharacterContact(u64 characterKey,
                                  JPH::BodyID characterInnerBodyID,
                                  u64 characterUserData,
                                  JPH::BodyID otherBodyID,
                                  u64 otherUserData,
                                  const glm::vec3& contactPoint,
                                  const glm::vec3& contactNormal,
                                  bool isTrigger) {
            if (otherBodyID.IsInvalid() || characterKey == 0) return;
            const CharPairKey key{ characterKey, otherBodyID.GetIndexAndSequenceNumber() };
            PendingRecord rec;
            rec.BodyA = characterInnerBodyID;
            rec.BodyB = otherBodyID;
            rec.UserDataA = characterUserData;
            rec.UserDataB = otherUserData;
            rec.Point = contactPoint;
            rec.Normal = contactNormal;
            rec.Impulse = 0.0f;
            rec.IsTrigger = isTrigger;

            std::lock_guard<std::mutex> lock(m_Mutex);
            m_CurrentCharPairs[key] = rec;
        }

        void NotifyBodyRemoved(JPH::BodyID bodyID) {
            if (bodyID.IsInvalid()) return;
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_RemovedBodyRawIDs.push_back(bodyID.GetIndexAndSequenceNumber());
        }

        void NotifyCharacterRemoved(u64 characterKey, JPH::BodyID innerBodyID = JPH::BodyID()) {
            std::lock_guard<std::mutex> lock(m_Mutex);
            if (characterKey != 0) {
                m_RemovedCharKeys.push_back(characterKey);
            }
            if (!innerBodyID.IsInvalid()) {
                m_RemovedBodyRawIDs.push_back(innerBodyID.GetIndexAndSequenceNumber());
            }
        }

        void DrainAndReconcile(const JPH::PhysicsSystem& system, std::vector<PhysicsContactEvent>& outEvents) {
            outEvents.clear();

            std::vector<PendingRecord> joltEvents;
            std::vector<PairKey> joltRemovals;
            std::unordered_map<CharPairKey, PendingRecord, CharPairKeyHash> currentCharPairs;
            std::unordered_set<uint32_t> removedBodies;
            std::unordered_set<u64> removedCharKeys;

            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                joltEvents.swap(m_PendingJoltEvents);
                joltRemovals.swap(m_PendingJoltRemovals);
                currentCharPairs.swap(m_CurrentCharPairs);
                for (uint32_t raw : m_RemovedBodyRawIDs) {
                    removedBodies.insert(raw);
                }
                m_RemovedBodyRawIDs.clear();
                for (u64 charKey : m_RemovedCharKeys) {
                    removedCharKeys.insert(charKey);
                }
                m_RemovedCharKeys.clear();
            }

            auto isCharPairRemoved = [&](const CharPairKey& k, const PendingRecord& rec) {
                return removedCharKeys.contains(k.CharacterKey) ||
                       removedBodies.contains(k.OtherBodyRawID) ||
                       (!rec.BodyA.IsInvalid() && removedBodies.contains(rec.BodyA.GetIndexAndSequenceNumber()));
            };

            // 1. Emit synthetic Exit events first for explicitly removed/disabled/destroyed bodies or characters
            if (!removedBodies.empty() || !removedCharKeys.empty()) {
                for (auto it = m_ActiveJoltPairs.begin(); it != m_ActiveJoltPairs.end();) {
                    if (removedBodies.contains(it->first.Low) || removedBodies.contains(it->first.High)) {
                        outEvents.push_back(MakeEvent(it->second, PhysicsContactEventType::Exit));
                        it = m_ActiveJoltPairs.erase(it);
                    } else {
                        ++it;
                    }
                }
                for (auto it = m_ActiveCharPairs.begin(); it != m_ActiveCharPairs.end();) {
                    if (isCharPairRemoved(it->first, it->second)) {
                        outEvents.push_back(MakeEvent(it->second, PhysicsContactEventType::Exit));
                        it = m_ActiveCharPairs.erase(it);
                    } else {
                        ++it;
                    }
                }
                for (auto it = currentCharPairs.begin(); it != currentCharPairs.end();) {
                    if (isCharPairRemoved(it->first, it->second)) {
                        it = currentCharPairs.erase(it);
                    } else {
                        ++it;
                    }
                }
            }

            // 2. Deduplicate Jolt rigid/sensor contacts recorded during this PhysicsSystem::Update
            std::unordered_map<PairKey, PendingRecord, PairKeyHash> stepJoltPairs;
            for (const auto& rec : joltEvents) {
                if (removedBodies.contains(rec.Key.Low) || removedBodies.contains(rec.Key.High)) {
                    continue;
                }
                auto [it, inserted] = stepJoltPairs.emplace(rec.Key, rec);
                if (!inserted && rec.Impulse > it->second.Impulse) {
                    it->second = rec;
                }
            }

            for (const auto& [key, rec] : stepJoltPairs) {
                auto activeIt = m_ActiveJoltPairs.find(key);
                const bool alreadyActive = (activeIt != m_ActiveJoltPairs.end());
                m_ActiveJoltPairs[key] = rec;
                outEvents.push_back(MakeEvent(rec, alreadyActive ? PhysicsContactEventType::Stay : PhysicsContactEventType::Enter));
            }

            // 3. Process Jolt OnContactRemoved notifications
            if (!joltRemovals.empty()) {
                std::unordered_set<PairKey, PairKeyHash> uniqueRemovals(joltRemovals.begin(), joltRemovals.end());
                for (const auto& key : uniqueRemovals) {
                    if (stepJoltPairs.contains(key)) continue;
                    auto activeIt = m_ActiveJoltPairs.find(key);
                    if (activeIt == m_ActiveJoltPairs.end()) continue;
                    if (!system.WereBodiesInContact(activeIt->second.BodyA, activeIt->second.BodyB)) {
                        outEvents.push_back(MakeEvent(activeIt->second, PhysicsContactEventType::Exit));
                        m_ActiveJoltPairs.erase(activeIt);
                    }
                }
            }

            // 4. Reconcile CharacterVirtual step contacts against previous step
            for (const auto& [key, rec] : currentCharPairs) {
                const bool alreadyActive = m_ActiveCharPairs.contains(key);
                outEvents.push_back(MakeEvent(rec, alreadyActive ? PhysicsContactEventType::Stay : PhysicsContactEventType::Enter));
            }
            for (const auto& [key, prevRec] : m_ActiveCharPairs) {
                if (!currentCharPairs.contains(key)) {
                    outEvents.push_back(MakeEvent(prevRec, PhysicsContactEventType::Exit));
                }
            }
            m_ActiveCharPairs = std::move(currentCharPairs);
        }

        void Clear() {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_PendingJoltEvents.clear();
            m_PendingJoltRemovals.clear();
            m_CurrentCharPairs.clear();
            m_RemovedBodyRawIDs.clear();
            m_RemovedCharKeys.clear();
            m_ActiveJoltPairs.clear();
            m_ActiveCharPairs.clear();
        }

    private:
        struct PairKey {
            uint32_t Low = 0;
            uint32_t High = 0;
            bool operator==(const PairKey& other) const = default;
        };

        struct PairKeyHash {
            size_t operator()(const PairKey& k) const noexcept {
                return (static_cast<size_t>(k.Low) << 32) ^ static_cast<size_t>(k.High);
            }
        };

        struct CharPairKey {
            u64 CharacterKey = 0;
            uint32_t OtherBodyRawID = 0;
            bool operator==(const CharPairKey& other) const = default;
        };

        struct CharPairKeyHash {
            size_t operator()(const CharPairKey& k) const noexcept {
                return static_cast<size_t>(k.CharacterKey * 11400714819323198485ull) ^
                       (static_cast<size_t>(k.OtherBodyRawID) << 1);
            }
        };

        struct PendingRecord {
            PairKey Key;
            JPH::BodyID BodyA;
            JPH::BodyID BodyB;
            u64 UserDataA = 0;
            u64 UserDataB = 0;
            glm::vec3 Point{ 0.0f };
            glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
            float Impulse = 0.0f;
            bool IsTrigger = false;
            bool IsPersisted = false;
        };

        static PairKey MakePairKey(JPH::BodyID a, JPH::BodyID b) {
            const uint32_t ra = a.GetIndexAndSequenceNumber();
            const uint32_t rb = b.GetIndexAndSequenceNumber();
            return (ra <= rb) ? PairKey{ ra, rb } : PairKey{ rb, ra };
        }

        static PhysicsContactEvent MakeEvent(const PendingRecord& rec, PhysicsContactEventType type) {
            return PhysicsContactEvent{
                rec.BodyA,
                rec.BodyB,
                rec.UserDataA,
                rec.UserDataB,
                rec.Point,
                rec.Normal,
                rec.Impulse,
                rec.IsTrigger,
                type
            };
        }

        void RecordJoltContact(const JPH::Body& inBody1,
                               const JPH::Body& inBody2,
                               const JPH::ContactManifold& inManifold,
                               bool persisted) {
            const JPH::BodyID id1 = inBody1.GetID();
            const JPH::BodyID id2 = inBody2.GetID();
            const PairKey key = MakePairKey(id1, id2);
            const bool body1IsLow = (id1.GetIndexAndSequenceNumber() <= id2.GetIndexAndSequenceNumber());

            PendingRecord rec;
            rec.Key = key;
            rec.BodyA = body1IsLow ? id1 : id2;
            rec.BodyB = body1IsLow ? id2 : id1;
            rec.UserDataA = body1IsLow ? inBody1.GetUserData() : inBody2.GetUserData();
            rec.UserDataB = body1IsLow ? inBody2.GetUserData() : inBody1.GetUserData();
            rec.IsTrigger = inBody1.IsSensor() || inBody2.IsSensor();
            rec.IsPersisted = persisted;

            if (!inManifold.mRelativeContactPointsOn1.empty()) {
                rec.Point = ToGlm(inManifold.GetWorldSpaceContactPointOn1(0));
            } else {
                rec.Point = 0.5f * (ToGlm(inBody1.GetPosition()) + ToGlm(inBody2.GetPosition()));
            }
            const glm::vec3 worldNormal = ToGlm(inManifold.mWorldSpaceNormal);
            rec.Normal = body1IsLow ? worldNormal : -worldNormal;

            const glm::vec3 relVel = ToGlm(inBody1.GetLinearVelocity() - inBody2.GetLinearVelocity());
            rec.Impulse = std::abs(glm::dot(relVel, worldNormal));

            std::lock_guard<std::mutex> lock(m_Mutex);
            m_PendingJoltEvents.push_back(rec);
        }

        mutable std::mutex m_Mutex;
        std::vector<PendingRecord> m_PendingJoltEvents;
        std::vector<PairKey> m_PendingJoltRemovals;
        std::unordered_map<CharPairKey, PendingRecord, CharPairKeyHash> m_CurrentCharPairs;
        std::vector<uint32_t> m_RemovedBodyRawIDs;
        std::vector<u64> m_RemovedCharKeys;

        std::unordered_map<PairKey, PendingRecord, PairKeyHash> m_ActiveJoltPairs;
        std::unordered_map<CharPairKey, PendingRecord, CharPairKeyHash> m_ActiveCharPairs;
    };

}
