#pragma once
#include <Kite/JobSystem.hpp>
#include <Kite/Types.hpp>
#include <Kite/PhysicsLayers.hpp>
#include <Kite/PhysicsMath.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/KiteJoltMaterial.hpp>
#include <Jolt/Jolt.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyID.h>
#include <Jolt/Physics/Body/BodyLockMulti.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/CollisionDispatch.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/EstimateCollisionResponse.h>
#include <glm/glm.hpp>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kite {

    struct PhysicsContactValidateQuery {
        JPH::BodyID BodyA;
        JPH::BodyID BodyB;
        u64 UserDataA = 0;
        u64 UserDataB = 0;
        glm::vec3 PositionA{ 0.0f };
        glm::vec3 PositionB{ 0.0f };
        glm::vec3 LinearVelocityA{ 0.0f };
        glm::vec3 LinearVelocityB{ 0.0f };
        glm::vec3 ContactPointA{ 0.0f };
        glm::vec3 ContactPointB{ 0.0f };
        // Direction separating BodyA from BodyB (surface normal on BodyB pushing BodyA out).
        // Per Jolt contract: MotionType(BodyA) >= MotionType(BodyB) (Dynamic >= Kinematic >= Static).
        glm::vec3 SeparationNormalForA{ 0.0f, 1.0f, 0.0f };
        float PenetrationDepth = 0.0f;
        uint32_t SubShapeIndexA = 0;
        uint32_t SubShapeIndexB = 0;
        u8 LayerA = 0;
        u8 LayerB = 0;
        bool IsDynamicA = false;
        bool IsKinematicA = false;
        bool IsSensorA = false;
        bool IsDynamicB = false;
        bool IsKinematicB = false;
        bool IsSensorB = false;
    };

    using ContactValidateFn = std::function<JPH::ValidateResult(const PhysicsContactValidateQuery&)>;
    using ContactValidateCallback = ContactValidateFn;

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
        float RelativeImpactSpeed = 0.0f;
        float NormalImpulse = 0.0f;
        uint32_t SurfaceTagA = 0;
        uint32_t SurfaceTagB = 0;
        uint32_t SubShapeIndexA = 0;
        uint32_t SubShapeIndexB = 0;
        bool IsTrigger = false;
        PhysicsContactEventType Type = PhysicsContactEventType::Enter;
    };

    struct PhysicsDebugContactSample {
        glm::vec3 Point{ 0.0f };
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
        bool IsTrigger = false;
    };

    /**
     * @brief Thread-safe Jolt contact & trigger collector drained on the owner thread in PostStepSync.
     *
     * Jolt worker callbacks write into cache-line-aligned per-worker slots indexed by
     * JobSystem::GetCurrentThreadIndex() without mutex locks, and fall back to a guarded
     * slot for external non-enkiTS threads. DrainAndReconcile() merges and sorts events
     * deterministically on the owner thread and never locks BodyInterface off-thread.
     */
    class PhysicsContactCollector final : public JPH::ContactListener {
    public:
        PhysicsContactCollector() {
            const size_t initialSlots = std::max<size_t>(1u, static_cast<size_t>(JobSystem::GetSchedulerThreadCapacity()));
            m_WorkerSlots.resize(initialSlots);
        }

        void SetContactValidateCallback(ContactValidateCallback callback) {
            std::shared_ptr<const ContactValidateCallback> next;
            if (callback) {
                next = std::make_shared<const ContactValidateCallback>(std::move(callback));
            }
            {
                std::lock_guard<std::mutex> lock(m_ValidateMutex);
                m_ValidateCallback = std::move(next);
                m_HasValidateCallback.store(static_cast<bool>(m_ValidateCallback), std::memory_order_release);
            }
        }

        void ClearContactValidateCallback() {
            SetContactValidateCallback(nullptr);
        }

        JPH::ValidateResult ValidateContact(const PhysicsContactValidateQuery& query) const {
            const auto cb = GetValidateCallbackSnapshot();
            if (!cb || !(*cb)) {
                return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
            }
            return (*cb)(query);
        }

        JPH::ValidateResult OnContactValidate(const JPH::Body& inBody1,
                                              const JPH::Body& inBody2,
                                              JPH::RVec3Arg inBaseOffset,
                                              const JPH::CollideShapeResult& inCollisionResult) override {
            const auto cb = GetValidateCallbackSnapshot();
            if (cb && *cb) {
                PhysicsContactValidateQuery query;
                query.BodyA = inBody1.GetID();
                query.BodyB = inBody2.GetID();
                query.UserDataA = inBody1.GetUserData();
                query.UserDataB = inBody2.GetUserData();
                query.PositionA = ToGlm(inBody1.GetPosition());
                query.PositionB = ToGlm(inBody2.GetPosition());
                query.LinearVelocityA = ToGlm(inBody1.GetLinearVelocity());
                query.LinearVelocityB = ToGlm(inBody2.GetLinearVelocity());
                query.ContactPointA = ToGlm(inBaseOffset + JPH::RVec3(inCollisionResult.mContactPointOn1));
                query.ContactPointB = ToGlm(inBaseOffset + JPH::RVec3(inCollisionResult.mContactPointOn2));
                const float penLenSq = inCollisionResult.mPenetrationAxis.LengthSq();
                query.SeparationNormalForA = (penLenSq > 1e-12f)
                    ? glm::normalize(-ToGlm(inCollisionResult.mPenetrationAxis))
                    : glm::vec3(0.0f, 1.0f, 0.0f);
                query.PenetrationDepth = inCollisionResult.mPenetrationDepth;
                query.SubShapeIndexA = inCollisionResult.mSubShapeID1.GetValue();
                query.SubShapeIndexB = inCollisionResult.mSubShapeID2.GetValue();
                query.LayerA = Layers::GetGameLayer(inBody1.GetObjectLayer());
                query.LayerB = Layers::GetGameLayer(inBody2.GetObjectLayer());
                query.IsDynamicA = inBody1.IsDynamic();
                query.IsKinematicA = inBody1.IsKinematic();
                query.IsSensorA = inBody1.IsSensor();
                query.IsDynamicB = inBody2.IsDynamic();
                query.IsKinematicB = inBody2.IsKinematic();
                query.IsSensorB = inBody2.IsSensor();
                const JPH::ValidateResult cbRes = (*cb)(query);
                if (cbRes != JPH::ValidateResult::AcceptAllContactsForThisBodyPair &&
                    cbRes != JPH::ValidateResult::AcceptContact) {
                    return cbRes;
                }
            }

            if (!inBody1.IsSensor() && !inBody2.IsSensor()) {
                const JPH::PhysicsMaterial* rawMat1 = inBody1.GetShape()
                    ? inBody1.GetShape()->GetMaterial(inCollisionResult.mSubShapeID1)
                    : nullptr;
                const JPH::PhysicsMaterial* rawMat2 = inBody2.GetShape()
                    ? inBody2.GetShape()->GetMaterial(inCollisionResult.mSubShapeID2)
                    : nullptr;
                const KiteJoltMaterial* kiteMat1 = JPH::DynamicCast<KiteJoltMaterial>(rawMat1);
                const KiteJoltMaterial* kiteMat2 = JPH::DynamicCast<KiteJoltMaterial>(rawMat2);
                if ((kiteMat1 && kiteMat1->IsTrigger()) || (kiteMat2 && kiteMat2->IsTrigger())) {
                    RecordSubShapeTriggerContact(inBody1, inBody2, inBaseOffset, inCollisionResult, kiteMat1, kiteMat2);
                    return JPH::ValidateResult::RejectContact;
                }
            }
            return JPH::ValidateResult::AcceptContact;
        }

        void OnContactAdded(const JPH::Body& inBody1,
                            const JPH::Body& inBody2,
                            const JPH::ContactManifold& inManifold,
                            JPH::ContactSettings& ioSettings) override {
            RecordJoltContact(inBody1, inBody2, inManifold, ioSettings, false);
        }

        void OnContactPersisted(const JPH::Body& inBody1,
                                const JPH::Body& inBody2,
                                const JPH::ContactManifold& inManifold,
                                JPH::ContactSettings& ioSettings) override {
            RecordJoltContact(inBody1, inBody2, inManifold, ioSettings, true);
        }

        void OnContactRemoved(const JPH::SubShapeIDPair& inSubShapePair) override {
            const PairKey key = MakePairKey(inSubShapePair.GetBody1ID(), inSubShapePair.GetBody2ID(), false);
            WithCurrentWriteSlot([&](WorkerSlot& slot) {
                slot.JoltRemovals.push_back(key);
            });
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
            rec.RelativeImpactSpeed = 0.0f;
            rec.NormalImpulse = 0.0f;
            rec.IsTrigger = isTrigger;

            WithCurrentWriteSlot([&](WorkerSlot& slot) {
                slot.CharPairs.emplace_back(key, rec);
            });
        }

        void NotifyBodyRemoved(JPH::BodyID bodyID) {
            if (bodyID.IsInvalid()) return;
            const uint32_t rawID = bodyID.GetIndexAndSequenceNumber();
            WithCurrentWriteSlot([&](WorkerSlot& slot) {
                slot.RemovedBodyRawIDs.push_back(rawID);
            });
        }

        void NotifyCharacterRemoved(u64 characterKey, JPH::BodyID innerBodyID = JPH::BodyID()) {
            WithCurrentWriteSlot([&](WorkerSlot& slot) {
                if (characterKey != 0) {
                    slot.RemovedCharKeys.push_back(characterKey);
                }
                if (!innerBodyID.IsInvalid()) {
                    slot.RemovedBodyRawIDs.push_back(innerBodyID.GetIndexAndSequenceNumber());
                }
            });
        }

        void DrainAndReconcile(const JPH::PhysicsSystem& system, std::vector<PhysicsContactEvent>& outEvents) {
            outEvents.clear();

            m_DrainJoltEventsScratch.clear();
            m_DrainJoltRemovalsScratch.clear();
            m_DrainCurrentCharPairsScratch.clear();
            m_DrainRemovedBodiesScratch.clear();
            m_DrainRemovedCharKeysScratch.clear();
            m_DrainStepJoltPairsScratch.clear();
            m_DrainUniqueRemovalsScratch.clear();
            m_DrainTriggerEraseScratch.clear();

            auto drainSlot = [&](WorkerSlot& slot) {
                if (!slot.JoltEvents.empty()) {
                    m_DrainJoltEventsScratch.insert(
                        m_DrainJoltEventsScratch.end(), slot.JoltEvents.begin(), slot.JoltEvents.end());
                    slot.JoltEvents.clear();
                }
                if (!slot.JoltRemovals.empty()) {
                    m_DrainJoltRemovalsScratch.insert(
                        m_DrainJoltRemovalsScratch.end(), slot.JoltRemovals.begin(), slot.JoltRemovals.end());
                    slot.JoltRemovals.clear();
                }
                if (!slot.CharPairs.empty()) {
                    for (const auto& [k, rec] : slot.CharPairs) {
                        m_DrainCurrentCharPairsScratch[k] = rec;
                    }
                    slot.CharPairs.clear();
                }
                if (!slot.RemovedBodyRawIDs.empty()) {
                    for (uint32_t raw : slot.RemovedBodyRawIDs) {
                        m_DrainRemovedBodiesScratch.insert(raw);
                    }
                    slot.RemovedBodyRawIDs.clear();
                }
                if (!slot.RemovedCharKeys.empty()) {
                    for (u64 charKey : slot.RemovedCharKeys) {
                        m_DrainRemovedCharKeysScratch.insert(charKey);
                    }
                    slot.RemovedCharKeys.clear();
                }
            };

            for (WorkerSlot& slot : m_WorkerSlots) {
                drainSlot(slot);
            }
            {
                std::lock_guard<std::mutex> lock(m_FallbackMutex);
                drainSlot(m_FallbackSlot);
            }

            auto isCharPairRemoved = [&](const CharPairKey& k, const PendingRecord& rec) {
                return m_DrainRemovedCharKeysScratch.contains(k.CharacterKey) ||
                       m_DrainRemovedBodiesScratch.contains(k.OtherBodyRawID) ||
                       (!rec.BodyA.IsInvalid() && m_DrainRemovedBodiesScratch.contains(rec.BodyA.GetIndexAndSequenceNumber()));
            };

            // 1. Emit synthetic Exit events first for explicitly removed/disabled/destroyed bodies or characters
            if (!m_DrainRemovedBodiesScratch.empty() || !m_DrainRemovedCharKeysScratch.empty()) {
                for (auto it = m_ActiveJoltPairs.begin(); it != m_ActiveJoltPairs.end();) {
                    if (m_DrainRemovedBodiesScratch.contains(it->first.Low) || m_DrainRemovedBodiesScratch.contains(it->first.High)) {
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
                for (auto it = m_DrainCurrentCharPairsScratch.begin(); it != m_DrainCurrentCharPairsScratch.end();) {
                    if (isCharPairRemoved(it->first, it->second)) {
                        it = m_DrainCurrentCharPairsScratch.erase(it);
                    } else {
                        ++it;
                    }
                }
            }

            // 2. Deduplicate Jolt rigid/sensor contacts recorded during this PhysicsSystem::Update
            auto pairKeyLess = [](const PairKey& a, const PairKey& b) {
                if (a.Low != b.Low) return a.Low < b.Low;
                if (a.High != b.High) return a.High < b.High;
                return a.IsTrigger < b.IsTrigger;
            };
            auto isBetterRecord = [](const PendingRecord& cand, const PendingRecord& cur) {
                if (cand.NormalImpulse != cur.NormalImpulse) {
                    return cand.NormalImpulse > cur.NormalImpulse;
                }
                if (cand.RelativeImpactSpeed != cur.RelativeImpactSpeed) {
                    return cand.RelativeImpactSpeed > cur.RelativeImpactSpeed;
                }
                if (cand.SubShapeIndexA != cur.SubShapeIndexA) {
                    return cand.SubShapeIndexA < cur.SubShapeIndexA;
                }
                if (cand.SubShapeIndexB != cur.SubShapeIndexB) {
                    return cand.SubShapeIndexB < cur.SubShapeIndexB;
                }
                if (cand.Point.x != cur.Point.x) return cand.Point.x < cur.Point.x;
                if (cand.Point.y != cur.Point.y) return cand.Point.y < cur.Point.y;
                return cand.Point.z < cur.Point.z;
            };

            for (const auto& rec : m_DrainJoltEventsScratch) {
                if (m_DrainRemovedBodiesScratch.contains(rec.Key.Low) || m_DrainRemovedBodiesScratch.contains(rec.Key.High)) {
                    continue;
                }
                m_DrainStepJoltPairsScratch.push_back(rec);
            }
            std::sort(m_DrainStepJoltPairsScratch.begin(), m_DrainStepJoltPairsScratch.end(),
                      [&](const PendingRecord& a, const PendingRecord& b) {
                          if (a.Key != b.Key) {
                              return pairKeyLess(a.Key, b.Key);
                          }
                          return isBetterRecord(a, b);
                      });
            m_DrainStepJoltPairsScratch.erase(
                std::unique(m_DrainStepJoltPairsScratch.begin(), m_DrainStepJoltPairsScratch.end(),
                            [](const PendingRecord& a, const PendingRecord& b) { return a.Key == b.Key; }),
                m_DrainStepJoltPairsScratch.end());

            auto stepContainsKey = [&](const PairKey& k) {
                auto it = std::lower_bound(m_DrainStepJoltPairsScratch.begin(), m_DrainStepJoltPairsScratch.end(), k,
                                           [&](const PendingRecord& rec, const PairKey& needle) {
                                               return pairKeyLess(rec.Key, needle);
                                           });
                return it != m_DrainStepJoltPairsScratch.end() && it->Key == k;
            };

            for (const PendingRecord& rec : m_DrainStepJoltPairsScratch) {
                auto activeIt = m_ActiveJoltPairs.find(rec.Key);
                const bool alreadyActive = (activeIt != m_ActiveJoltPairs.end());
                m_ActiveJoltPairs[rec.Key] = rec;
                outEvents.push_back(MakeEvent(rec, alreadyActive ? PhysicsContactEventType::Stay : PhysicsContactEventType::Enter));
            }

            // 3. Process Jolt OnContactRemoved notifications (deferring triggers to sleeping-sensor overlap check)
            if (!m_DrainJoltRemovalsScratch.empty()) {
                m_DrainUniqueRemovalsScratch.assign(m_DrainJoltRemovalsScratch.begin(), m_DrainJoltRemovalsScratch.end());
                std::sort(m_DrainUniqueRemovalsScratch.begin(), m_DrainUniqueRemovalsScratch.end(), pairKeyLess);
                m_DrainUniqueRemovalsScratch.erase(
                    std::unique(m_DrainUniqueRemovalsScratch.begin(), m_DrainUniqueRemovalsScratch.end()),
                    m_DrainUniqueRemovalsScratch.end());
                for (const auto& key : m_DrainUniqueRemovalsScratch) {
                    if (stepContainsKey(key)) continue;
                    auto activeIt = m_ActiveJoltPairs.find(key);
                    if (activeIt == m_ActiveJoltPairs.end()) continue;
                    if (activeIt->second.IsTrigger) continue;
                    if (!system.WereBodiesInContact(activeIt->second.BodyA, activeIt->second.BodyB)) {
                        outEvents.push_back(MakeEvent(activeIt->second, PhysicsContactEventType::Exit));
                        m_ActiveJoltPairs.erase(activeIt);
                    }
                }
            }

            // 3.5. Maintain OnTriggerStay for active sensor pairs even when the dynamic body sleeps inside the trigger
            for (auto& [key, rec] : m_ActiveJoltPairs) {
                if (!rec.IsTrigger || stepContainsKey(key)) continue;
                if (AreSensorPairStillOverlapping(system, rec.BodyA, rec.BodyB)) {
                    rec.RelativeImpactSpeed = 0.0f;
                    rec.NormalImpulse = 0.0f;
                    outEvents.push_back(MakeEvent(rec, PhysicsContactEventType::Stay));
                } else {
                    outEvents.push_back(MakeEvent(rec, PhysicsContactEventType::Exit));
                    m_DrainTriggerEraseScratch.push_back(key);
                }
            }
            for (const PairKey& k : m_DrainTriggerEraseScratch) {
                m_ActiveJoltPairs.erase(k);
            }

            // 4. Reconcile CharacterVirtual step contacts against previous step
            for (const auto& [key, rec] : m_DrainCurrentCharPairsScratch) {
                const bool alreadyActive = m_ActiveCharPairs.contains(key);
                outEvents.push_back(MakeEvent(rec, alreadyActive ? PhysicsContactEventType::Stay : PhysicsContactEventType::Enter));
            }
            for (const auto& [key, prevRec] : m_ActiveCharPairs) {
                if (!m_DrainCurrentCharPairsScratch.contains(key)) {
                    outEvents.push_back(MakeEvent(prevRec, PhysicsContactEventType::Exit));
                }
            }
            m_ActiveCharPairs.swap(m_DrainCurrentCharPairsScratch);
            m_DrainCurrentCharPairsScratch.clear();

            // 5. Sort output deterministically so multi-worker scheduling cannot perturb event order
            std::sort(outEvents.begin(), outEvents.end(), [](const PhysicsContactEvent& a, const PhysicsContactEvent& b) {
                if (a.Type != b.Type) return static_cast<u8>(a.Type) < static_cast<u8>(b.Type);
                if (a.IsTrigger != b.IsTrigger) return a.IsTrigger < b.IsTrigger;
                const u32 a0 = a.BodyA.GetIndexAndSequenceNumber();
                const u32 b0 = b.BodyA.GetIndexAndSequenceNumber();
                if (a0 != b0) return a0 < b0;
                const u32 a1 = a.BodyB.GetIndexAndSequenceNumber();
                const u32 b1 = b.BodyB.GetIndexAndSequenceNumber();
                if (a1 != b1) return a1 < b1;
                if (a.SubShapeIndexA != b.SubShapeIndexA) return a.SubShapeIndexA < b.SubShapeIndexA;
                if (a.SubShapeIndexB != b.SubShapeIndexB) return a.SubShapeIndexB < b.SubShapeIndexB;
                if (a.UserDataA != b.UserDataA) return a.UserDataA < b.UserDataA;
                return a.UserDataB < b.UserDataB;
            });
        }

        void PrepareForStep() {
            const size_t desiredSlots = std::max<size_t>(1u, static_cast<size_t>(JobSystem::GetSchedulerThreadCapacity()));
            if (m_WorkerSlots.size() < desiredSlots) {
                m_WorkerSlots.resize(desiredSlots);
            }
            for (WorkerSlot& slot : m_WorkerSlots) {
                slot.DebugContacts.clear();
            }
            {
                std::lock_guard<std::mutex> lock(m_FallbackMutex);
                m_FallbackSlot.DebugContacts.clear();
            }
            m_StepDebugContacts.clear();
        }

        void BeginDebugStep() {
            PrepareForStep();
        }

        void CopyDebugContacts(std::vector<PhysicsDebugContactSample>& outSamples) const {
            outSamples.clear();
            for (const WorkerSlot& slot : m_WorkerSlots) {
                for (const auto& sample : slot.DebugContacts) {
                    if (outSamples.size() >= 1024) break;
                    outSamples.push_back(sample);
                }
                if (outSamples.size() >= 1024) break;
            }
            if (outSamples.size() < 1024) {
                std::lock_guard<std::mutex> lock(m_FallbackMutex);
                for (const auto& sample : m_FallbackSlot.DebugContacts) {
                    if (outSamples.size() >= 1024) break;
                    outSamples.push_back(sample);
                }
            }
        }

        void Clear() {
            auto clearSlot = [](WorkerSlot& slot) {
                slot.JoltEvents.clear();
                slot.JoltRemovals.clear();
                slot.CharPairs.clear();
                slot.RemovedBodyRawIDs.clear();
                slot.RemovedCharKeys.clear();
                slot.DebugContacts.clear();
            };
            for (WorkerSlot& slot : m_WorkerSlots) {
                clearSlot(slot);
            }
            {
                std::lock_guard<std::mutex> lock(m_FallbackMutex);
                clearSlot(m_FallbackSlot);
            }
            m_ActiveJoltPairs.clear();
            m_ActiveCharPairs.clear();
            m_StepDebugContacts.clear();
        }

    private:
        struct PairKey {
            uint32_t Low = 0;
            uint32_t High = 0;
            uint8_t IsTrigger = 0;
            bool operator==(const PairKey& other) const = default;
        };

        struct PairKeyHash {
            size_t operator()(const PairKey& k) const noexcept {
                return ((static_cast<size_t>(k.Low) << 32) ^ static_cast<size_t>(k.High)) ^
                       (static_cast<size_t>(k.IsTrigger) * 11400714819323198485ull);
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
            float RelativeImpactSpeed = 0.0f;
            float NormalImpulse = 0.0f;
            uint32_t SurfaceTagA = 0;
            uint32_t SurfaceTagB = 0;
            uint32_t SubShapeIndexA = 0;
            uint32_t SubShapeIndexB = 0;
            bool IsTrigger = false;
            bool IsPersisted = false;
        };

        static PairKey MakePairKey(JPH::BodyID a, JPH::BodyID b, bool isTrigger = false) {
            const uint32_t ra = a.GetIndexAndSequenceNumber();
            const uint32_t rb = b.GetIndexAndSequenceNumber();
            const uint8_t trig = isTrigger ? 1u : 0u;
            return (ra <= rb) ? PairKey{ ra, rb, trig } : PairKey{ rb, ra, trig };
        }

        static PhysicsContactEvent MakeEvent(const PendingRecord& rec, PhysicsContactEventType type) {
            return PhysicsContactEvent{
                rec.BodyA,
                rec.BodyB,
                rec.UserDataA,
                rec.UserDataB,
                rec.Point,
                rec.Normal,
                rec.RelativeImpactSpeed,
                rec.NormalImpulse,
                rec.SurfaceTagA,
                rec.SurfaceTagB,
                rec.SubShapeIndexA,
                rec.SubShapeIndexB,
                rec.IsTrigger,
                type
            };
        }

        static bool AreSensorPairStillOverlapping(const JPH::PhysicsSystem& system,
                                                  JPH::BodyID bodyA,
                                                  JPH::BodyID bodyB) {
            if (bodyA.IsInvalid() || bodyB.IsInvalid()) return false;
            const JPH::BodyID ids[2] = { bodyA, bodyB };
            JPH::BodyLockMultiRead lock(system.GetBodyLockInterface(), ids, 2);
            const JPH::Body* b0 = lock.GetBody(0);
            const JPH::Body* b1 = lock.GetBody(1);
            if (!b0 || !b1 || !b0->IsInBroadPhase() || !b1->IsInBroadPhase()) return false;
            if (!b0->GetWorldSpaceBounds().Overlaps(b1->GetWorldSpaceBounds())) return false;

            JPH::CollideShapeSettings colSettings;
            colSettings.mMaxSeparationDistance = 0.0f;
            colSettings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
            const JPH::RVec3 com0 = b0->GetCenterOfMassPosition();
            const JPH::RMat44 comT0 = JPH::RMat44::sRotationTranslation(b0->GetRotation(), JPH::RVec3::sZero());
            const JPH::RMat44 comT1 = JPH::RMat44::sRotationTranslation(
                b1->GetRotation(), b1->GetCenterOfMassPosition() - com0);

            if (b0->IsSensor() || b1->IsSensor()) {
                JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> collector;
                JPH::CollisionDispatch::sCollideShapeVsShape(
                    b0->GetShape(),
                    b1->GetShape(),
                    JPH::Vec3::sReplicate(1.0f),
                    JPH::Vec3::sReplicate(1.0f),
                    comT0.ToMat44(),
                    comT1.ToMat44(),
                    JPH::SubShapeIDCreator(),
                    JPH::SubShapeIDCreator(),
                    colSettings,
                    collector);
                return collector.HadHit();
            }

            class TriggerSubShapeCollector final : public JPH::CollideShapeCollector {
            public:
                TriggerSubShapeCollector(const JPH::Shape* s0, const JPH::Shape* s1) : m_S0(s0), m_S1(s1) {}
                void AddHit(const JPH::CollideShapeResult& inResult) override {
                    const auto* km0 = m_S0 ? JPH::DynamicCast<KiteJoltMaterial>(m_S0->GetMaterial(inResult.mSubShapeID1)) : nullptr;
                    const auto* km1 = m_S1 ? JPH::DynamicCast<KiteJoltMaterial>(m_S1->GetMaterial(inResult.mSubShapeID2)) : nullptr;
                    if ((km0 && km0->IsTrigger()) || (km1 && km1->IsTrigger())) {
                        m_HitTrigger = true;
                        ForceEarlyOut();
                    }
                }
                bool HadTriggerHit() const { return m_HitTrigger; }
            private:
                const JPH::Shape* m_S0 = nullptr;
                const JPH::Shape* m_S1 = nullptr;
                bool m_HitTrigger = false;
            };

            TriggerSubShapeCollector collector(b0->GetShape(), b1->GetShape());
            JPH::CollisionDispatch::sCollideShapeVsShape(
                b0->GetShape(),
                b1->GetShape(),
                JPH::Vec3::sReplicate(1.0f),
                JPH::Vec3::sReplicate(1.0f),
                comT0.ToMat44(),
                comT1.ToMat44(),
                JPH::SubShapeIDCreator(),
                JPH::SubShapeIDCreator(),
                colSettings,
                collector);
            return collector.HadTriggerHit();
        }

        void RecordSubShapeTriggerContact(const JPH::Body& inBody1,
                                          const JPH::Body& inBody2,
                                          JPH::RVec3Arg inBaseOffset,
                                          const JPH::CollideShapeResult& inCollisionResult,
                                          const KiteJoltMaterial* kiteMat1,
                                          const KiteJoltMaterial* kiteMat2) {
            const JPH::BodyID id1 = inBody1.GetID();
            const JPH::BodyID id2 = inBody2.GetID();
            const bool body1IsLow = (id1.GetIndexAndSequenceNumber() <= id2.GetIndexAndSequenceNumber());

            PendingRecord rec;
            rec.Key = MakePairKey(id1, id2, true);
            rec.BodyA = body1IsLow ? id1 : id2;
            rec.BodyB = body1IsLow ? id2 : id1;
            rec.UserDataA = body1IsLow ? inBody1.GetUserData() : inBody2.GetUserData();
            rec.UserDataB = body1IsLow ? inBody2.GetUserData() : inBody1.GetUserData();
            const uint32_t tag1 = kiteMat1 ? kiteMat1->GetSurfaceTagId() : 0u;
            const uint32_t tag2 = kiteMat2 ? kiteMat2->GetSurfaceTagId() : 0u;
            rec.SurfaceTagA = body1IsLow ? tag1 : tag2;
            rec.SurfaceTagB = body1IsLow ? tag2 : tag1;
            rec.SubShapeIndexA = body1IsLow ? inCollisionResult.mSubShapeID1.GetValue() : inCollisionResult.mSubShapeID2.GetValue();
            rec.SubShapeIndexB = body1IsLow ? inCollisionResult.mSubShapeID2.GetValue() : inCollisionResult.mSubShapeID1.GetValue();
            rec.IsTrigger = true;
            rec.IsPersisted = false;
            rec.Point = ToGlm(inBaseOffset + JPH::RVec3(inCollisionResult.mContactPointOn1));
            const float penLenSq = inCollisionResult.mPenetrationAxis.LengthSq();
            const glm::vec3 worldNormal = (penLenSq > 1e-12f)
                ? glm::normalize(-ToGlm(inCollisionResult.mPenetrationAxis))
                : glm::vec3(0.0f, 1.0f, 0.0f);
            rec.Normal = body1IsLow ? worldNormal : -worldNormal;

            WithCurrentWriteSlot([&](WorkerSlot& slot) {
                slot.JoltEvents.push_back(rec);
                if (slot.DebugContacts.size() < 1024) {
                    slot.DebugContacts.push_back({ rec.Point, rec.Normal, rec.IsTrigger });
                }
            });
        }

        void RecordJoltContact(const JPH::Body& inBody1,
                               const JPH::Body& inBody2,
                               const JPH::ContactManifold& inManifold,
                               JPH::ContactSettings& ioSettings,
                               bool persisted) {
            const JPH::BodyID id1 = inBody1.GetID();
            const JPH::BodyID id2 = inBody2.GetID();
            const bool body1IsLow = (id1.GetIndexAndSequenceNumber() <= id2.GetIndexAndSequenceNumber());

            const JPH::PhysicsMaterial* rawMat1 = inBody1.GetShape()
                ? inBody1.GetShape()->GetMaterial(inManifold.mSubShapeID1)
                : nullptr;
            const JPH::PhysicsMaterial* rawMat2 = inBody2.GetShape()
                ? inBody2.GetShape()->GetMaterial(inManifold.mSubShapeID2)
                : nullptr;
            const KiteJoltMaterial* kiteMat1 = JPH::DynamicCast<KiteJoltMaterial>(rawMat1);
            const KiteJoltMaterial* kiteMat2 = JPH::DynamicCast<KiteJoltMaterial>(rawMat2);

            if (kiteMat1 != nullptr || kiteMat2 != nullptr) {
                const float f1 = kiteMat1 ? kiteMat1->GetFriction() : inBody1.GetFriction();
                const float f2 = kiteMat2 ? kiteMat2->GetFriction() : inBody2.GetFriction();
                const PhysicsCombineMode fc1 = kiteMat1 ? kiteMat1->GetFrictionCombine() : PhysicsCombineMode::Average;
                const PhysicsCombineMode fc2 = kiteMat2 ? kiteMat2->GetFrictionCombine() : PhysicsCombineMode::Average;

                const float r1 = kiteMat1 ? kiteMat1->GetRestitution() : inBody1.GetRestitution();
                const float r2 = kiteMat2 ? kiteMat2->GetRestitution() : inBody2.GetRestitution();
                const PhysicsCombineMode rc1 = kiteMat1 ? kiteMat1->GetRestitutionCombine() : PhysicsCombineMode::Max;
                const PhysicsCombineMode rc2 = kiteMat2 ? kiteMat2->GetRestitutionCombine() : PhysicsCombineMode::Max;

                ioSettings.mCombinedFriction = std::max(0.0f, PhysicsMaterial::CombineValues(f1, f2, fc1, fc2));
                ioSettings.mCombinedRestitution = std::clamp(PhysicsMaterial::CombineValues(r1, r2, rc1, rc2), 0.0f, 1.0f);
            }

            const bool isTriggerContact = inBody1.IsSensor() || inBody2.IsSensor() ||
                (kiteMat1 && kiteMat1->IsTrigger()) || (kiteMat2 && kiteMat2->IsTrigger());
            const PairKey key = MakePairKey(id1, id2, isTriggerContact);

            PendingRecord rec;
            rec.Key = key;
            rec.BodyA = body1IsLow ? id1 : id2;
            rec.BodyB = body1IsLow ? id2 : id1;
            rec.UserDataA = body1IsLow ? inBody1.GetUserData() : inBody2.GetUserData();
            rec.UserDataB = body1IsLow ? inBody2.GetUserData() : inBody1.GetUserData();
            const uint32_t tag1 = kiteMat1 ? kiteMat1->GetSurfaceTagId() : 0u;
            const uint32_t tag2 = kiteMat2 ? kiteMat2->GetSurfaceTagId() : 0u;
            rec.SurfaceTagA = body1IsLow ? tag1 : tag2;
            rec.SurfaceTagB = body1IsLow ? tag2 : tag1;
            rec.SubShapeIndexA = body1IsLow ? inManifold.mSubShapeID1.GetValue() : inManifold.mSubShapeID2.GetValue();
            rec.SubShapeIndexB = body1IsLow ? inManifold.mSubShapeID2.GetValue() : inManifold.mSubShapeID1.GetValue();
            rec.IsTrigger = isTriggerContact;
            rec.IsPersisted = persisted;

            if (!inManifold.mRelativeContactPointsOn1.empty()) {
                rec.Point = ToGlm(inManifold.GetWorldSpaceContactPointOn1(0));
            } else {
                rec.Point = 0.5f * (ToGlm(inBody1.GetPosition()) + ToGlm(inBody2.GetPosition()));
            }
            const glm::vec3 worldNormal = ToGlm(inManifold.mWorldSpaceNormal);
            rec.Normal = body1IsLow ? worldNormal : -worldNormal;

            const glm::vec3 relVel = ToGlm(inBody1.GetLinearVelocity() - inBody2.GetLinearVelocity());
            rec.RelativeImpactSpeed = std::abs(glm::dot(relVel, worldNormal));

            if (!rec.IsTrigger && !inManifold.mRelativeContactPointsOn1.empty()) {
                JPH::CollisionEstimationResult est;
                JPH::EstimateCollisionResponse(
                    inBody1,
                    inBody2,
                    inManifold,
                    est,
                    ioSettings.mCombinedFriction,
                    ioSettings.mCombinedRestitution);
                float totalNormalImpulse = 0.0f;
                for (const auto& imp : est.mImpulses) {
                    totalNormalImpulse += std::max(0.0f, imp.mContactImpulse);
                }
                rec.NormalImpulse = totalNormalImpulse;
            }

            WithCurrentWriteSlot([&](WorkerSlot& slot) {
                slot.JoltEvents.push_back(rec);
                if (slot.DebugContacts.size() < 1024) {
                    slot.DebugContacts.push_back({ rec.Point, rec.Normal, rec.IsTrigger });
                }
            });
        }

        struct alignas(64) WorkerSlot {
            std::vector<PendingRecord> JoltEvents;
            std::vector<PairKey> JoltRemovals;
            std::vector<std::pair<CharPairKey, PendingRecord>> CharPairs;
            std::vector<uint32_t> RemovedBodyRawIDs;
            std::vector<u64> RemovedCharKeys;
            std::vector<PhysicsDebugContactSample> DebugContacts;
        };

        template <typename Fn>
        void WithCurrentWriteSlot(Fn&& fn) {
            const u32 tid = JobSystem::GetCurrentThreadIndex();
            if (tid < m_WorkerSlots.size()) {
                fn(m_WorkerSlots[tid]);
                return;
            }
            std::lock_guard<std::mutex> lock(m_FallbackMutex);
            fn(m_FallbackSlot);
        }

        std::shared_ptr<const ContactValidateCallback> GetValidateCallbackSnapshot() const {
            if (!m_HasValidateCallback.load(std::memory_order_acquire)) {
                return nullptr;
            }
            std::lock_guard<std::mutex> lock(m_ValidateMutex);
            return m_ValidateCallback;
        }

        mutable std::mutex m_ValidateMutex;
        std::shared_ptr<const ContactValidateCallback> m_ValidateCallback;
        std::atomic<bool> m_HasValidateCallback{ false };

        std::vector<WorkerSlot> m_WorkerSlots;
        mutable std::mutex m_FallbackMutex;
        WorkerSlot m_FallbackSlot;
        std::vector<PhysicsDebugContactSample> m_StepDebugContacts;

        std::unordered_map<PairKey, PendingRecord, PairKeyHash> m_ActiveJoltPairs;
        std::unordered_map<CharPairKey, PendingRecord, CharPairKeyHash> m_ActiveCharPairs;

        // Reusable owner-thread scratch containers for zero-alloc DrainAndReconcile
        std::vector<PendingRecord> m_DrainJoltEventsScratch;
        std::vector<PairKey> m_DrainJoltRemovalsScratch;
        std::unordered_map<CharPairKey, PendingRecord, CharPairKeyHash> m_DrainCurrentCharPairsScratch;
        std::unordered_set<uint32_t> m_DrainRemovedBodiesScratch;
        std::unordered_set<u64> m_DrainRemovedCharKeysScratch;
        std::vector<PendingRecord> m_DrainStepJoltPairsScratch;
        std::vector<PairKey> m_DrainUniqueRemovalsScratch;
        std::vector<PairKey> m_DrainTriggerEraseScratch;
    };

}
