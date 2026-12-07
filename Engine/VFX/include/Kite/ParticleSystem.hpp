#pragma once
#include <Kite/Export.hpp>

#include <Kite/ParticlePool.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <Kite/ParticleVectorField.hpp>
#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#include <string_view>
#include <unordered_map>

namespace Kite {

    struct VFXFixedName {
        static constexpr size_t kCapacity = 64;
        char Data[kCapacity]{};
        uint8_t Length = 0;

        VFXFixedName() = default;
        explicit VFXFixedName(const char* s) { Assign(s ? std::string_view(s) : std::string_view{}); }
        explicit VFXFixedName(const std::string& s) { Assign(std::string_view(s)); }
        explicit VFXFixedName(std::string_view sv) { Assign(sv); }

        VFXFixedName& operator=(const char* s) {
            Assign(s ? std::string_view(s) : std::string_view{});
            return *this;
        }
        VFXFixedName& operator=(const std::string& s) {
            Assign(std::string_view(s));
            return *this;
        }
        VFXFixedName& operator=(std::string_view sv) {
            Assign(sv);
            return *this;
        }

        void Assign(std::string_view sv) {
            const size_t n = std::min(sv.size(), kCapacity - 1);
            if (n > 0) {
                std::memcpy(Data, sv.data(), n);
            }
            Data[n] = '\0';
            Length = static_cast<uint8_t>(n);
        }

        void clear() {
            Data[0] = '\0';
            Length = 0;
        }

        bool empty() const { return Length == 0; }
        size_t size() const { return Length; }
        const char* c_str() const { return Data; }
        std::string_view View() const { return std::string_view(Data, Length); }
        operator std::string_view() const { return View(); }

        bool operator==(const VFXFixedName& other) const { return View() == other.View(); }
        bool operator==(std::string_view other) const { return View() == other; }
    };

    struct BurstRuntimeState {
        uint32_t CompletedCycles = 0;
        float NextTriggerTime = 0.0f;
    };

    struct ParticleEvent {
        VFXFixedName SourceEmitterName;
        VFXFixedName TargetEmitterName;
        SubEmitterTrigger Trigger = SubEmitterTrigger::Collision;
        glm::vec3 WorldPosition{ 0.0f };
        glm::vec3 WorldVelocity{ 0.0f };
        glm::vec4 Color{ 1.0f };
        uint32_t Count = 10;
        bool InheritColor = true;
        bool InheritVelocity = false;
        float VelocityInheritScale = 1.0f;
        glm::vec3 WorldNormal{ 0.0f, 1.0f, 0.0f };
        uint32_t SourceParticleUID = 0;
        uint32_t EventSeq = 0;
        uint32_t SourceEmitterIndex = 0;
    };

    struct SceneWindSampler {
        using SampleFnType = glm::vec3 (*)(void* user, const glm::vec3& worldPos);
        SampleFnType SampleFn = nullptr;
        void* User = nullptr;
    };

    class ParticleSystem {
    public:
        using SubEmitterCallback = std::function<void(SubEmitterTrigger trigger, const std::string& targetName, const glm::vec3& pos, const glm::vec3& vel, const glm::vec4& color, uint32_t count)>;

        KITE_API explicit ParticleSystem(const ParticleEmitterConfig& config = ParticleEmitterConfig());
        ~ParticleSystem() = default;

        KITE_API void Update(float dt,
                    const glm::vec3& emitterWorldPos = glm::vec3(0.0f),
                    const glm::quat& emitterWorldRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                    const glm::vec3& emitterWorldScale = glm::vec3(1.0f));

        KITE_API void EmitBurst(uint32_t count,
                       const glm::vec3& emitterWorldPos = glm::vec3(0.0f),
                       const glm::quat& emitterWorldRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                    const glm::vec3& emitterWorldScale = glm::vec3(1.0f));

        void SetEmitting(bool emitting) { m_IsEmitting = emitting; }
        bool IsEmitting() const { return m_IsEmitting; }

        KITE_API void Reset();
        KITE_API void Prewarm(float prewarmSeconds, float fixedStepSeconds = 1.0f / 60.0f);
        void NotifyTeleportCut() { ++m_ContinuityEpoch; }
        uint32_t GetContinuityEpoch() const { return m_ContinuityEpoch; }
        uint64_t GetTeleportCutCount() const { return m_TeleportCutCount; }
        void SetSuppressExternalCallbacks(bool suppress) { m_SuppressExternalCallbacks = suppress; }
        bool AreExternalCallbacksSuppressed() const { return m_SuppressExternalCallbacks; }
        void SetEmitterTransform(const glm::vec3& position, const glm::quat& rotation, const glm::vec3& scale = glm::vec3(1)) {
            m_WorldPosition = position; m_WorldRotation = rotation; m_WorldScale = scale;
        }

        const ParticlePool& GetPool() const { return m_Pool; }
        ParticlePool& GetPool() { return m_Pool; }

        const ParticleEmitterConfig& GetConfig() const { return m_Config; }
        ParticleEmitterConfig& GetConfig() { return m_Config; }
        KITE_API void SetConfig(const ParticleEmitterConfig& config);

        KITE_API uint32_t GetActiveParticleCount() const;
        float GetTotalSimulationTime() const { return m_TotalSimulationTime; }
        float GetEmitterTime() const { return m_EmitterTime; }
        uint64_t GetCollisionCount() const { return m_CollisionCount; }
        uint64_t GetCollisionQueriesUsedThisTick() const { return m_CollisionQueriesUsedThisTick; }
        uint64_t GetDroppedCollisionQueryCount() const { return m_DroppedCollisionQueries; }
        uint64_t GetDroppedEventCount() const { return m_DroppedEvents; }
        uint64_t GetDroppedSpawnCount() const { return m_DroppedSpawns; }
        uint64_t GetSpawnedThisTick() const { return m_SpawnedThisTick; }
        void SetEmissionScale(float scale) { m_EmissionScale = (std::isfinite(scale) && scale >= 0.0f) ? scale : 0.0f; }
        float GetEmissionScale() const { return m_EmissionScale; }
        void SetSceneSpawnBudget(uint32_t* sceneParticlesRemaining, uint64_t* sceneDroppedSpawns) {
            m_SceneSpawnBudgetRemaining = sceneParticlesRemaining;
            m_SceneDroppedSpawns = sceneDroppedSpawns;
        }
        void SetMaxQueuedEvents(uint32_t maxEvents) { m_MaxQueuedEvents = std::max(1u, maxEvents); }
        uint32_t GetMaxQueuedEvents() const { return m_MaxQueuedEvents; }
        void SetEmitterIndex(uint32_t index) { m_EmitterIndex = index; }
        uint32_t GetEmitterIndex() const { return m_EmitterIndex; }
        void SetCollisionQueryBudget(uint32_t* sceneBudgetRemaining, uint64_t* sceneDroppedQueries) {
            m_SceneQueryBudgetRemaining = sceneBudgetRemaining;
            m_SceneDroppedQueries = sceneDroppedQueries;
        }
        void SetSceneWindSampler(SceneWindSampler sampler) { m_SceneWindSampler = sampler; }
        bool GetLastCollisionWorldPosition(glm::vec3& outWorldPos) const {
            if (!m_HasLastCollisionWorldPos) return false;
            outWorldPos = m_LastCollisionWorldPos;
            return true;
        }

        KITE_API void SetSeed(uint32_t seed);
        uint32_t GetSeed() const { return m_InitialSeed; }
        KITE_API void SetDeterministicIdentity(uint32_t instanceSeed, uint32_t emitterSalt);
        uint32_t GetInstanceSeed() const { return m_InstanceSeed; }
        uint32_t GetEmitterSalt() const { return m_EmitterSalt; }
        std::mt19937& GetRNG() { return m_RNG; }

        // Sub-Emitter & Multi-Emitter Child Management
        void SetSubEmitterCallback(SubEmitterCallback cb) { m_SubEmitterCallback = std::move(cb); }
        KITE_API void AddChildSystem(const std::string& name, const std::shared_ptr<ParticleSystem>& child);
        KITE_API void RemoveChildSystem(const std::string& name);
        KITE_API std::shared_ptr<ParticleSystem> GetChildSystem(const std::string& name) const;
        const std::unordered_map<std::string, std::shared_ptr<ParticleSystem>>& GetChildSystems() const { return m_ChildSystems; }

        const std::vector<ParticleEvent>& GetEventQueue() const { return m_EventQueue; }
        void ClearEventQueue() { m_EventQueue.clear(); }
        void DrainEvents(std::vector<ParticleEvent>& outEvents) {
            outEvents.insert(outEvents.end(), m_EventQueue.begin(), m_EventQueue.end());
            m_EventQueue.clear();
        }
        KITE_API void SpawnInherited(const glm::vec3& worldPos,
                            const glm::vec3& inheritedVel,
                            const glm::vec4& inheritedColor,
                            bool inheritColor,
                            bool inheritVel,
                            uint32_t count,
                            float velocityInheritScale = 1.0f);

    private:
        KITE_API void SpawnParticle(const glm::vec3& emitterWorldPos, const glm::quat& emitterWorldRot);
        KITE_API void SpawnParticleAt(const glm::vec3& emitterWorldPos,
                             const glm::quat& emitterWorldRot,
                             const glm::vec3& emitterWorldScale);
        KITE_API void DispatchSubEmitters(SubEmitterTrigger trigger,
                                 const glm::vec3& pos,
                                 const glm::vec3& vel,
                                 const glm::vec4& color,
                                 const glm::vec3& surfaceNormal = glm::vec3(0.0f, 1.0f, 0.0f),
                                 uint32_t sourceParticleUID = 0);

    private:
        ParticleEmitterConfig m_Config;
        ParticlePool m_Pool;

        glm::vec3 m_WorldPosition{0}, m_WorldScale{1};
        glm::quat m_WorldRotation{1,0,0,0};
        glm::vec3 m_PrevWorldPosition{0}, m_PrevWorldScale{1};
        glm::quat m_PrevWorldRotation{1,0,0,0};
        glm::vec3 m_EmitterWorldVelocity{0};
        glm::vec3 m_LastCollisionWorldPos{0};
        bool m_HasPrevWorldTransform = false;
        bool m_HasLastCollisionWorldPos = false;
        float m_SpawnAccumulator = 0.0f;
        float m_DistanceAccumulator = 0.0f;
        float m_DelayElapsed = 0.0f;
        float m_BurstTimer = 0.0f;
        float m_TotalSimulationTime = 0.0f;
        float m_EmitterTime = 0.0f;
        uint64_t m_CollisionCount = 0;
        uint64_t m_CollisionQueriesUsedThisTick = 0;
        uint64_t m_DroppedCollisionQueries = 0;
        uint64_t m_DroppedEvents = 0;
        uint64_t m_DroppedSpawns = 0;
        uint64_t m_SpawnedThisTick = 0;
        uint64_t m_TeleportCutCount = 0;
        float m_EmissionScale = 1.0f;
        uint32_t m_ContinuityEpoch = 0;
        uint32_t m_LastContinuityEpoch = 0;
        uint32_t m_EmitterIndex = 0;
        uint32_t m_NextEventSeq = 1;
        uint32_t m_MaxQueuedEvents = 500;
        uint32_t* m_SceneQueryBudgetRemaining = nullptr;
        uint64_t* m_SceneDroppedQueries = nullptr;
        uint32_t* m_SceneSpawnBudgetRemaining = nullptr;
        uint64_t* m_SceneDroppedSpawns = nullptr;
        bool m_SuppressExternalCallbacks = false;
        bool m_IsEmitting = true;

        uint32_t m_InitialSeed = 1337;
        uint32_t m_InstanceSeed = 1337;
        uint32_t m_EmitterSalt = 1;
        uint32_t m_NextSpawnUID = 1;
        uint32_t m_BurstDrawCounter = 0;
        uint32_t m_EventDrawCounter = 0;
        bool m_HasExplicitIdentity = false;
        std::mt19937 m_RNG{ 1337 };

        std::vector<BurstRuntimeState> m_BurstRuntime;
        SubEmitterCallback m_SubEmitterCallback;
        SceneWindSampler m_SceneWindSampler{};
        std::unordered_map<std::string, std::shared_ptr<ParticleSystem>> m_ChildSystems;
        std::vector<ParticleEvent> m_EventQueue;
        std::shared_ptr<const ParticleVectorFieldData> m_VectorFieldCache;
        std::string m_CachedVectorFieldPath;
    };

}
