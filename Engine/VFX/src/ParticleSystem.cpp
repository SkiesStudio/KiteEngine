#include <Kite/ParticleSystem.hpp>
#include <Kite/ParticleMeshSampler.hpp>
#include <Kite/VFXHashPRNG.hpp>
#include <iostream>
#include <cmath>
#include <algorithm>
#include <limits>
#include <unordered_set>

namespace Kite {

    ParticleSystem::ParticleSystem(const ParticleEmitterConfig &config)
        : m_Config(config), m_Pool(config.MaxParticles), m_IsEmitting(config.PlayOnAwake),
          m_EmitterSalt(VFXHashPRNG::HashString32(config.Name)) {
        m_BurstRuntime.resize(m_Config.Bursts.size());
        for (size_t i = 0; i < m_Config.Bursts.size(); ++i) {
            m_BurstRuntime[i].CompletedCycles = 0;
            m_BurstRuntime[i].NextTriggerTime = m_Config.Bursts[i].Time;
        }
    }

    void ParticleSystem::SetConfig(const ParticleEmitterConfig& config) {
        bool scheduleChanged = config.Bursts.size() != m_Config.Bursts.size();
        if (!scheduleChanged) for (size_t i=0; i<config.Bursts.size(); ++i) {
            const auto& a=config.Bursts[i]; const auto& b=m_Config.Bursts[i];
            if (a.Time!=b.Time || a.Cycles!=b.Cycles || a.Interval!=b.Interval) scheduleChanged=true;
        }
        m_Config = config;
        if (!m_Config.VectorField.Enabled || m_Config.VectorField.VectorFieldPath != m_CachedVectorFieldPath) {
            m_VectorFieldCache.reset();
            m_CachedVectorFieldPath.clear();
        }
        if (config.MaxParticles != m_Pool.GetCapacity()) m_Pool.Allocate(config.MaxParticles);
        if (scheduleChanged) {
            m_BurstRuntime.resize(m_Config.Bursts.size());
            for (size_t i=0; i<m_Config.Bursts.size(); ++i) {
                auto& state=m_BurstRuntime[i]; const auto& burst=m_Config.Bursts[i];
                state.CompletedCycles=0; state.NextTriggerTime=burst.Time;
                // Edits take effect from now; they never replay elapsed events.
                if (state.NextTriggerTime < m_EmitterTime) {
                    if (burst.Interval > 0) {
                        auto skipped=static_cast<uint32_t>(std::ceil((m_EmitterTime-burst.Time)/burst.Interval));
                        state.CompletedCycles=skipped; state.NextTriggerTime+=skipped*burst.Interval;
                    } else { state.CompletedCycles=1; state.NextTriggerTime=std::numeric_limits<float>::infinity(); }
                }
            }
        }
    }

    void ParticleSystem::SetSeed(uint32_t seed) {
        m_InitialSeed = seed;
        m_InstanceSeed = seed;
        if (!m_HasExplicitIdentity) {
            m_EmitterSalt = VFXHashPRNG::HashString32(m_Config.Name);
        }
        m_NextSpawnUID = 1;
        m_BurstDrawCounter = 0;
        m_EventDrawCounter = 0;
        m_RNG.seed(seed);
    }

    void ParticleSystem::SetDeterministicIdentity(uint32_t instanceSeed, uint32_t emitterSalt) {
        m_HasExplicitIdentity = true;
        m_InstanceSeed = instanceSeed;
        m_EmitterSalt = (emitterSalt == 0u) ? 1u : emitterSalt;
        m_NextSpawnUID = 1;
        m_BurstDrawCounter = 0;
        m_EventDrawCounter = 0;
    }

    uint32_t ParticleSystem::GetActiveParticleCount() const {
        uint32_t count = m_Pool.GetActiveCount();
        for (const auto& [name, child] : m_ChildSystems) {
            if (child) count += child->GetActiveParticleCount();
        }
        return count;
    }

    void ParticleSystem::Reset() {
        m_Pool.Reset();
        m_SpawnAccumulator = 0.0f;
        m_DistanceAccumulator = 0.0f;
        m_DelayElapsed = 0.0f;
        m_BurstTimer = 0.0f;
        m_TotalSimulationTime = 0.0f;
        m_EmitterTime = 0.0f;
        m_CollisionCount = 0;
        m_DroppedCollisionQueries = 0;
        m_CollisionQueriesUsedThisTick = 0;
        m_DroppedEvents = 0;
        m_DroppedSpawns = 0;
        m_SpawnedThisTick = 0;
        m_NextSpawnUID = 1;
        m_NextEventSeq = 1;
        m_BurstDrawCounter = 0;
        m_EventDrawCounter = 0;
        m_HasPrevWorldTransform = false;
        m_HasLastCollisionWorldPos = false;
        m_LastCollisionWorldPos = glm::vec3(0.0f);
        m_PrevWorldPosition = glm::vec3(0.0f);
        m_PrevWorldScale = glm::vec3(1.0f);
        m_PrevWorldRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        m_EmitterWorldVelocity = glm::vec3(0.0f);
        m_TeleportCutCount = 0;
        m_ContinuityEpoch = 0;
        m_LastContinuityEpoch = 0;
        m_RNG.seed(m_InitialSeed);
        m_EventQueue.clear();
        m_VectorFieldCache.reset();
        m_CachedVectorFieldPath.clear();

        m_BurstRuntime.resize(m_Config.Bursts.size());
        for (size_t i = 0; i < m_Config.Bursts.size(); ++i) {
            m_BurstRuntime[i].CompletedCycles = 0;
            m_BurstRuntime[i].NextTriggerTime = m_Config.Bursts[i].Time;
        }
        for (auto& burst : m_Config.Bursts) {
            burst.Reset();
        }
        for (auto& [name, child] : m_ChildSystems) {
            if (child) {
                child->SetSuppressExternalCallbacks(m_SuppressExternalCallbacks);
                child->Reset();
            }
        }
    }

    void ParticleSystem::Prewarm(float prewarmSeconds, float fixedStepSeconds) {
        const float clampedSeconds = std::clamp(prewarmSeconds, 0.0f, 10.0f);
        if (clampedSeconds <= 0.0f) return;

        const float step = (fixedStepSeconds > 0.0001f && std::isfinite(fixedStepSeconds))
            ? fixedStepSeconds
            : (1.0f / 60.0f);
        const uint32_t tickBudget = std::min<uint32_t>(
            600u, static_cast<uint32_t>(std::ceil(static_cast<double>(clampedSeconds) / static_cast<double>(step))));

        const bool prevSuppress = m_SuppressExternalCallbacks;
        const bool prevEmitting = m_IsEmitting;
        m_SuppressExternalCallbacks = true;
        m_IsEmitting = true;
        for (uint32_t t = 0; t < tickBudget; ++t) {
            Update(step, m_WorldPosition, m_WorldRotation, m_WorldScale);
        }
        m_EventQueue.clear();
        m_EmitterWorldVelocity = glm::vec3(0.0f);
        m_IsEmitting = prevEmitting;
        m_SuppressExternalCallbacks = prevSuppress;
    }

    void ParticleSystem::EmitBurst(uint32_t count, const glm::vec3& emitterWorldPos, const glm::quat& emitterWorldRot, const glm::vec3& emitterWorldScale) {
        SetEmitterTransform(emitterWorldPos, emitterWorldRot, emitterWorldScale);
        const uint32_t cap = m_Pool.GetCapacity();
        const uint32_t active = m_Pool.GetActiveCount();
        const uint32_t avail = (cap > active) ? (cap - active) : 0u;
        const uint32_t spawnable = std::min(count, avail);
        if (count > spawnable) {
            const uint32_t dropped = count - spawnable;
            m_DroppedSpawns += dropped;
            if (m_SceneDroppedSpawns) {
                *m_SceneDroppedSpawns += dropped;
            }
        }
        for (uint32_t i = 0; i < spawnable; ++i) {
            SpawnParticle(emitterWorldPos, emitterWorldRot);
        }
    }

    void ParticleSystem::AddChildSystem(const std::string& name, const std::shared_ptr<ParticleSystem>& child) {
        if (!child)
            return;
        std::unordered_set<const ParticleSystem *> visited;
        std::function<bool(const ParticleSystem *)> reachesThis = [&](const ParticleSystem *system) {
            if (system == this)
                return true;
            if (!visited.insert(system).second)
                return false;
            for (const auto &entry : system->m_ChildSystems)
                if (entry.second && reachesThis(entry.second.get()))
                    return true;
            return false;
        };
        if (reachesThis(child.get()))
            return;
        for (const auto &entry : m_ChildSystems)
            if (entry.first != name && entry.second == child)
                return;
        m_ChildSystems[name] = child;
    }

    void ParticleSystem::RemoveChildSystem(const std::string& name) {
        m_ChildSystems.erase(name);
    }

    std::shared_ptr<ParticleSystem> ParticleSystem::GetChildSystem(const std::string& name) const {
        auto it = m_ChildSystems.find(name);
        return (it != m_ChildSystems.end()) ? it->second : nullptr;
    }

    void ParticleSystem::DispatchSubEmitters(SubEmitterTrigger trigger,
                                             const glm::vec3& pos,
                                             const glm::vec3& vel,
                                             const glm::vec4& color,
                                             const glm::vec3& surfaceNormal,
                                             uint32_t sourceParticleUID) {
        if (!m_Config.Modules.SubEmitters) return;
        for (const auto& sub : m_Config.SubEmitters) {
            if (sub.Trigger == trigger) {
                const float probU = VFXHashPRNG::Float01(m_InstanceSeed, m_EmitterSalt, ++m_EventDrawCounter, VFXParamSalt::SubEmitterProb, 0u);
                if (sub.Probability >= 1.0f || probU < sub.Probability) {
                    const bool local = m_Config.SimulationSpace == ParticleSimulationSpace::Local;
                    const auto worldPos =
                        local ? m_WorldPosition + m_WorldRotation * (pos * m_WorldScale) : pos;
                    const auto worldVel = local ? m_WorldRotation * (vel * m_WorldScale) : vel;
                    const glm::vec3 worldNormal = local
                        ? (glm::length(m_WorldRotation * surfaceNormal) > 1e-5f
                               ? glm::normalize(m_WorldRotation * surfaceNormal)
                               : glm::vec3(0.0f, 1.0f, 0.0f))
                        : surfaceNormal;
                    if (m_SubEmitterCallback && !m_SuppressExternalCallbacks)
                        m_SubEmitterCallback(trigger, sub.TargetEmitterName, worldPos, worldVel, color,
                                             sub.EmitCount);
                    if (m_EventQueue.size() < m_MaxQueuedEvents) {
                        ParticleEvent ev;
                        ev.SourceEmitterName = m_Config.Name;
                        ev.TargetEmitterName = sub.TargetEmitterName;
                        ev.Trigger = trigger;
                        ev.WorldPosition = worldPos;
                        ev.WorldVelocity = worldVel;
                        ev.Color = color;
                        ev.Count = sub.EmitCount;
                        ev.InheritColor = sub.InheritColor;
                        ev.InheritVelocity = sub.InheritVelocity;
                        ev.VelocityInheritScale = sub.VelocityInheritance;
                        ev.WorldNormal = worldNormal;
                        ev.SourceParticleUID = sourceParticleUID;
                        ev.EventSeq = m_NextEventSeq++;
                        ev.SourceEmitterIndex = m_EmitterIndex;
                        m_EventQueue.push_back(std::move(ev));
                    } else {
                        ++m_DroppedEvents;
                    }
                    auto it = m_ChildSystems.find(sub.TargetEmitterName);
                    if (it != m_ChildSystems.end() && it->second) {
                        it->second->SetEmitterTransform(m_WorldPosition, m_WorldRotation, m_WorldScale);
                        it->second->SpawnInherited(worldPos, worldVel, color, sub.InheritColor,
                                                   sub.InheritVelocity, sub.EmitCount, sub.VelocityInheritance);
                    }
                }
            }
        }
    }

    void ParticleSystem::SpawnInherited(const glm::vec3& worldPos, const glm::vec3& inheritedVel, const glm::vec4& inheritedColor, bool inheritColor, bool inheritVel, uint32_t count, float velocityInheritScale) {
        const uint32_t MAX_SPAWNS_PER_BATCH = 200;
        count = std::min(count, MAX_SPAWNS_PER_BATCH);

        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t uid = m_NextSpawnUID++;
            glm::vec3 offset(0.0f);
            glm::vec3 dir(0.0f, 1.0f, 0.0f);
            if (m_Config.Modules.Shape) m_Config.Shape.SampleDeterministic(offset, dir, m_InstanceSeed, m_EmitterSalt, uid);

            ParticleSpawnData data;
            data.ParticleUID = uid;
            data.RandomFractions = glm::vec4(
                VFXHashPRNG::Float01(m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::SizeCurveFraction),
                VFXHashPRNG::Float01(m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::SpeedCurveFraction),
                VFXHashPRNG::Float01(m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::AlphaCurveFraction),
                VFXHashPRNG::Float01(m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::ColorFraction)
            );
            const bool local = m_Config.SimulationSpace == ParticleSimulationSpace::Local;
            glm::vec3 safeScale = m_WorldScale;
            for (int axis=0; axis<3; ++axis) if (std::abs(safeScale[axis]) < 0.0001f) safeScale[axis]=0.0001f;
            data.Position = local ? glm::inverse(m_WorldRotation) * (worldPos - m_WorldPosition) / safeScale + offset
                                  : worldPos + m_WorldRotation * (offset * m_WorldScale);
            float speed = VFXHashPRNG::Range(m_Config.InitialSpeed.Min, m_Config.InitialSpeed.Max,
                                             m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::InitialSpeed);
            data.Velocity = (local ? glm::normalize(dir) : m_WorldRotation * glm::normalize(dir)) * speed;
            if (inheritVel) {
                const glm::vec3 scaledVel = inheritedVel * velocityInheritScale;
                data.Velocity += local ? glm::inverse(m_WorldRotation) * scaledVel / safeScale : scaledVel;
            }
            data.Acceleration = m_Config.ConstantAcceleration;

            data.StartSize = VFXHashPRNG::Range(m_Config.StartSize.Min, m_Config.StartSize.Max,
                                                m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::StartSize);
            data.EndSize = VFXHashPRNG::Range(m_Config.EndSize.Min, m_Config.EndSize.Max,
                                              m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::EndSize);
            if (!local) {
                const float scale =
                    std::max({std::abs(m_WorldScale.x), std::abs(m_WorldScale.y), std::abs(m_WorldScale.z)});
                data.StartSize *= scale;
                data.EndSize *= scale;
            }

            glm::vec4 authoredStartCol = m_Config.StartColor * (m_Config.Modules.Color ? m_Config.ColorOverLifetime.Evaluate(0.0f) : glm::vec4(1));
            glm::vec4 authoredEndCol = m_Config.StartColor * (m_Config.Modules.Color ? m_Config.ColorOverLifetime.Evaluate(1.0f) : glm::vec4(1));
            if (inheritColor) {
                data.StartColor = authoredStartCol * inheritedColor;
                data.EndColor = authoredEndCol * inheritedColor;
            } else {
                data.StartColor = authoredStartCol;
                data.EndColor = authoredEndCol;
            }

            data.ColorMultiplier = inheritColor ? inheritedColor : glm::vec4(1);
            data.Lifetime = std::max(0.01f, VFXHashPRNG::Range(m_Config.Lifetime.Min, m_Config.Lifetime.Max,
                                                               m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::Lifetime));
            data.StartRotation = VFXHashPRNG::Range(m_Config.StartRotation.Min, m_Config.StartRotation.Max,
                                                    m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::StartRotation);
            data.AngularVelocity = VFXHashPRNG::Range(m_Config.AngularVelocity.Min, m_Config.AngularVelocity.Max,
                                                      m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::AngularVelocity);

            data.UVOffsetScale = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
            data.UVSubFrame = glm::vec4(0.0f);

            if (m_SceneSpawnBudgetRemaining != nullptr) {
                if (*m_SceneSpawnBudgetRemaining == 0u) {
                    const uint32_t dropped = count - i;
                    m_DroppedSpawns += dropped;
                    if (m_SceneDroppedSpawns) {
                        *m_SceneDroppedSpawns += dropped;
                    }
                    break;
                }
                --(*m_SceneSpawnBudgetRemaining);
            }
            uint32_t spawnedIdx = m_Pool.Spawn(data);
            if (spawnedIdx == ParticlePool::INVALID_INDEX) {
                const uint32_t dropped = count - i;
                m_DroppedSpawns += dropped;
                if (m_SceneDroppedSpawns) {
                    *m_SceneDroppedSpawns += dropped;
                }
                if (m_SceneSpawnBudgetRemaining != nullptr) {
                    ++(*m_SceneSpawnBudgetRemaining);
                }
                break;
            }
            ++m_SpawnedThisTick;
            DispatchSubEmitters(SubEmitterTrigger::Birth, data.Position, data.Velocity, data.StartColor,
                                glm::vec3(0.0f, 1.0f, 0.0f), uid);
        }
    }

    void ParticleSystem::SpawnParticle(const glm::vec3& emitterWorldPos, const glm::quat& emitterWorldRot) {
        SpawnParticleAt(emitterWorldPos, emitterWorldRot, m_WorldScale);
    }

    void ParticleSystem::SpawnParticleAt(const glm::vec3& emitterWorldPos,
                                         const glm::quat& emitterWorldRot,
                                         const glm::vec3& emitterWorldScale) {
        const uint32_t uid = m_NextSpawnUID++;
        glm::vec3 offset(0.0f);
        glm::vec3 dir(0.0f, 1.0f, 0.0f);
        if (m_Config.Modules.Shape) m_Config.Shape.SampleDeterministic(offset, dir, m_InstanceSeed, m_EmitterSalt, uid);

        ParticleSpawnData data;
        data.ParticleUID = uid;
        data.RandomFractions = glm::vec4(
            VFXHashPRNG::Float01(m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::SizeCurveFraction),
            VFXHashPRNG::Float01(m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::SpeedCurveFraction),
            VFXHashPRNG::Float01(m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::AlphaCurveFraction),
            VFXHashPRNG::Float01(m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::ColorFraction)
        );
        const float initialSpeed = VFXHashPRNG::Range(m_Config.InitialSpeed.Min, m_Config.InitialSpeed.Max,
                                                      m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::InitialSpeed);
        if (m_Config.SimulationSpace == ParticleSimulationSpace::World) {
            data.Position = emitterWorldPos + (emitterWorldRot * (offset * emitterWorldScale));
            data.Velocity = glm::normalize(emitterWorldRot * dir) * initialSpeed;
            if (m_Config.EmitterVelocityInheritance != 0.0f) {
                data.Velocity += m_EmitterWorldVelocity * m_Config.EmitterVelocityInheritance;
            }
        } else {
            data.Position = offset;
            data.Velocity = glm::normalize(dir) * initialSpeed;
            if (m_Config.EmitterVelocityInheritance != 0.0f) {
                glm::vec3 safeScale = emitterWorldScale;
                for (int axis = 0; axis < 3; ++axis) {
                    if (std::abs(safeScale[axis]) < 0.0001f) safeScale[axis] = 0.0001f;
                }
                data.Velocity += glm::inverse(emitterWorldRot) * (m_EmitterWorldVelocity * m_Config.EmitterVelocityInheritance) / safeScale;
            }
        }

        data.Acceleration = m_Config.ConstantAcceleration;
        data.StartSize = VFXHashPRNG::Range(m_Config.StartSize.Min, m_Config.StartSize.Max,
                                            m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::StartSize);
        data.EndSize = VFXHashPRNG::Range(m_Config.EndSize.Min, m_Config.EndSize.Max,
                                          m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::EndSize);
        if (m_Config.SimulationSpace == ParticleSimulationSpace::World) {
            const float scale =
                std::max({std::abs(emitterWorldScale.x), std::abs(emitterWorldScale.y), std::abs(emitterWorldScale.z)});
            data.StartSize *= scale;
            data.EndSize *= scale;
        }
        const glm::vec4 gradStart = m_Config.UseLinearColorGradient
            ? m_Config.LinearColorGradient.EvaluateLinear(0.0f)
            : m_Config.ColorOverLifetime.Evaluate(0.0f);
        const glm::vec4 gradEnd = m_Config.UseLinearColorGradient
            ? m_Config.LinearColorGradient.EvaluateLinear(1.0f)
            : m_Config.ColorOverLifetime.Evaluate(1.0f);
        data.StartColor = m_Config.StartColor * (m_Config.Modules.Color ? gradStart : glm::vec4(1));
        data.EndColor = m_Config.StartColor * (m_Config.Modules.Color ? gradEnd : glm::vec4(1));
        data.StartRotation = VFXHashPRNG::Range(m_Config.StartRotation.Min, m_Config.StartRotation.Max,
                                                m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::StartRotation);
        data.AngularVelocity = VFXHashPRNG::Range(m_Config.AngularVelocity.Min, m_Config.AngularVelocity.Max,
                                                  m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::AngularVelocity);
        data.Lifetime = VFXHashPRNG::Range(m_Config.Lifetime.Min, m_Config.Lifetime.Max,
                                           m_InstanceSeed, m_EmitterSalt, uid, VFXParamSalt::Lifetime);

        float lightingFlag = m_Config.LightingEnabled ? 1.0f : 0.0f;
        if (m_Config.Modules.TextureSheet && m_Config.TotalFrames > 1 && m_Config.TextureCols > 0 && m_Config.TextureRows > 0) {
            float scaleU = 1.0f / static_cast<float>(m_Config.TextureCols);
            float scaleV = 1.0f / static_cast<float>(m_Config.TextureRows);
            data.UVOffsetScale = glm::vec4(0.0f, 0.0f, scaleU, scaleV);
            uint32_t frameB = m_Config.SubFrameBlending ? std::min<uint32_t>(1u, m_Config.TotalFrames - 1u) : 0u;
            data.UVSubFrame = glm::vec4((frameB % m_Config.TextureCols) * scaleU,
                                        (frameB / m_Config.TextureCols) * scaleV,
                                        0.0f, lightingFlag);
        } else {
            data.UVOffsetScale = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
            data.UVSubFrame = glm::vec4(0.0f, 0.0f, 0.0f, lightingFlag);
        }

        if (m_Config.Enable3DOrientation ||
            m_Config.StartScale3D != glm::vec3(1.0f) ||
            m_Config.AngularVelocity3D != glm::vec3(0.0f) ||
            m_Config.StartRotation3DEuler != glm::vec3(0.0f)) {
            data.Has3DTransform = true;
            data.Scale3D = m_Config.StartScale3D;
            const glm::quat localQ = glm::quat(m_Config.StartRotation3DEuler);
            data.Orientation3D = (m_Config.SimulationSpace == ParticleSimulationSpace::World)
                ? glm::normalize(emitterWorldRot * localQ)
                : glm::normalize(localQ);
            data.AngularVelocity3D = m_Config.AngularVelocity3D;
        }

        if (m_SceneSpawnBudgetRemaining != nullptr) {
            if (*m_SceneSpawnBudgetRemaining == 0u) {
                ++m_DroppedSpawns;
                if (m_SceneDroppedSpawns) {
                    ++(*m_SceneDroppedSpawns);
                }
                return;
            }
            --(*m_SceneSpawnBudgetRemaining);
        }
        if (m_Pool.Spawn(data) == ParticlePool::INVALID_INDEX) {
            ++m_DroppedSpawns;
            if (m_SceneDroppedSpawns) {
                ++(*m_SceneDroppedSpawns);
            }
            if (m_SceneSpawnBudgetRemaining != nullptr) {
                ++(*m_SceneSpawnBudgetRemaining);
            }
            return;
        }
        ++m_SpawnedThisTick;

        // Only successful births generate events.
        DispatchSubEmitters(SubEmitterTrigger::Birth, data.Position, data.Velocity, data.StartColor,
                            glm::vec3(0.0f, 1.0f, 0.0f), uid);
    }

    void ParticleSystem::Update(float dt, const glm::vec3& emitterWorldPos, const glm::quat& emitterWorldRot, const glm::vec3& emitterWorldScale) {
        SetEmitterTransform(emitterWorldPos, emitterWorldRot, emitterWorldScale);
        if (dt <= 0.0f || !std::isfinite(dt))
            return;
        m_SpawnedThisTick = 0;
        m_CollisionQueriesUsedThisTick = 0;

        const glm::vec3 prevPos = m_HasPrevWorldTransform ? m_PrevWorldPosition : emitterWorldPos;
        const glm::quat prevRot = m_HasPrevWorldTransform ? m_PrevWorldRotation : emitterWorldRot;
        const glm::vec3 prevScale = m_HasPrevWorldTransform ? m_PrevWorldScale : emitterWorldScale;
        const float distMoved = m_HasPrevWorldTransform ? glm::length(emitterWorldPos - prevPos) : 0.0f;
        const bool externalEpochChanged = (m_ContinuityEpoch != m_LastContinuityEpoch);
        const bool thresholdExceeded =
            m_HasPrevWorldTransform && m_Config.TeleportThreshold > 0.0f && distMoved > m_Config.TeleportThreshold;
        const bool teleportCut = externalEpochChanged || thresholdExceeded;
        if (teleportCut) {
            ++m_TeleportCutCount;
            m_EmitterWorldVelocity = glm::vec3(0.0f);
            m_DistanceAccumulator = 0.0f;
            m_LastContinuityEpoch = m_ContinuityEpoch;
        } else if (m_HasPrevWorldTransform) {
            m_EmitterWorldVelocity = (emitterWorldPos - prevPos) / dt;
        } else {
            m_EmitterWorldVelocity = glm::vec3(0.0f);
        }

        m_TotalSimulationTime += dt;
        float effectiveEmitDt = 0.0f;
        if (m_IsEmitting) {
            const float delayRemaining = std::max(0.0f, m_Config.StartDelay - m_DelayElapsed);
            const float consumedDelay = std::min(dt, delayRemaining);
            m_DelayElapsed += consumedDelay;
            effectiveEmitDt = dt - consumedDelay;
        }
        float prevEmitterTime = m_EmitterTime;
        if (m_IsEmitting && effectiveEmitDt > 0.0f)
            m_EmitterTime += effectiveEmitDt; // Draining particles does not consume a not-yet-started emission window.

        if (!m_Config.Modules.Emission) {
            m_SpawnAccumulator = 0.0f;
            m_DistanceAccumulator = 0.0f;
        }
        bool isEmittingWindow = m_IsEmitting && (effectiveEmitDt > 0.0f);
        bool looped = false;
        if (m_Config.Duration > 0.0f) {
            if (m_Config.Looping) {
                if (m_EmitterTime >= m_Config.Duration) {
                    looped = true;
                }
            } else {
                if (prevEmitterTime >= m_Config.Duration) {
                    isEmittingWindow = false;
                }
            }
        }

        uint32_t burstEventsLeft = 64;
        auto processBursts = [&](float windowStart, float windowEnd) {
            for (size_t b = 0; b < m_Config.Bursts.size(); ++b) {
                if (b >= m_BurstRuntime.size()) continue;
                const auto& burst = m_Config.Bursts[b];
                auto& runtime = m_BurstRuntime[b];

                while ((burst.Cycles == 0 || runtime.CompletedCycles < burst.Cycles) &&
                       runtime.NextTriggerTime <= windowEnd && burstEventsLeft > 0) {
                    --burstEventsLeft;
                    const uint32_t drawSeq = ++m_BurstDrawCounter;
                    uint32_t count = burst.MinCount;
                    if (burst.MaxCount > burst.MinCount) {
                        const float uCount = VFXHashPRNG::Float01(m_InstanceSeed, m_EmitterSalt, drawSeq, VFXParamSalt::BurstCount, static_cast<uint32_t>(b));
                        count = burst.MinCount + std::min(burst.MaxCount - burst.MinCount,
                                                          static_cast<uint32_t>(uCount * static_cast<float>(burst.MaxCount - burst.MinCount + 1u)));
                    }
                    const uint32_t scaledCount = (m_EmissionScale <= 0.0f)
                        ? 0u
                        : static_cast<uint32_t>(std::lround(static_cast<double>(count) * static_cast<double>(m_EmissionScale)));
                    const float uProb = VFXHashPRNG::Float01(m_InstanceSeed, m_EmitterSalt, drawSeq, VFXParamSalt::BurstProb, static_cast<uint32_t>(b));
                    if (m_Config.Modules.Emission && scaledCount > 0 && (burst.Probability >= 1.0f || uProb <= burst.Probability)) {
                        EmitBurst(scaledCount, emitterWorldPos, emitterWorldRot, m_WorldScale);
                    }
                    runtime.CompletedCycles++;
                    if (burst.Interval > 0.0f) {
                        runtime.NextTriggerTime += burst.Interval;
                    } else {
                        runtime.NextTriggerTime = std::numeric_limits<float>::infinity();
                        break;
                    }
                }
            }
        };

        if (isEmittingWindow) {
            // Continuous particle spawning
            if (m_Config.Modules.Emission && m_Config.EmissionRate > 0.0f && m_EmissionScale > 0.0f) {
                float activeDt = effectiveEmitDt;
                if (!m_Config.Looping && m_Config.Duration > 0.0f && m_EmitterTime > m_Config.Duration) {
                    activeDt = std::max(0.0f, m_Config.Duration - prevEmitterTime);
                }
                m_SpawnAccumulator += activeDt * m_Config.EmissionRate * m_EmissionScale;
                const float whole = std::floor(m_SpawnAccumulator);
                uint32_t spawnBudget =
                    static_cast<uint32_t>(std::min(whole, static_cast<float>(m_Pool.GetCapacity())));
                m_SpawnAccumulator -= whole;
                for (uint32_t i = 0; i < spawnBudget; ++i) {
                    SpawnParticle(emitterWorldPos, emitterWorldRot);
                }
            }

            // Distance-based continuous spawning with sub-segment transform interpolation
            if (m_Config.Modules.Emission && m_Config.RateOverDistance > 0.0f && m_EmissionScale > 0.0f && !teleportCut && distMoved > 0.0f) {
                float distActiveDt = effectiveEmitDt;
                if (!m_Config.Looping && m_Config.Duration > 0.0f && m_EmitterTime > m_Config.Duration) {
                    distActiveDt = std::max(0.0f, m_Config.Duration - prevEmitterTime);
                }
                const float activeFraction = std::clamp(distActiveDt / dt, 0.0f, 1.0f);
                const float activeDist = distMoved * activeFraction;
                if (activeDist > 0.0f) {
                    m_DistanceAccumulator += activeDist * m_Config.RateOverDistance * m_EmissionScale;
                    const float wholeDist = std::floor(m_DistanceAccumulator);
                    const uint32_t distBudget =
                        static_cast<uint32_t>(std::min(wholeDist, static_cast<float>(m_Pool.GetCapacity())));
                    m_DistanceAccumulator -= wholeDist;
                    const float startFrac = 1.0f - (effectiveEmitDt / dt);
                    const float endFrac = std::min(1.0f, startFrac + (distActiveDt / dt));
                    for (uint32_t k = 0; k < distBudget; ++k) {
                        const float alpha = (static_cast<float>(k) + 0.5f) / static_cast<float>(distBudget);
                        const float segT = glm::mix(startFrac, endFrac, alpha);
                        const glm::vec3 subPos = glm::mix(prevPos, emitterWorldPos, segT);
                        const glm::quat subRot = glm::slerp(prevRot, emitterWorldRot, segT);
                        const glm::vec3 subScale = glm::mix(prevScale, emitterWorldScale, segT);
                        SpawnParticleAt(subPos, subRot, subScale);
                    }
                }
            }

            // Legacy periodic burst emission
            if (m_Config.BurstCount > 0 && m_Config.BurstInterval > 0.0f && m_EmissionScale > 0.0f) {
                const float activeDt = (!m_Config.Looping && m_Config.Duration > 0)
                                           ? std::min(effectiveEmitDt, std::max(0.0f, m_Config.Duration - prevEmitterTime))
                                           : effectiveEmitDt;
                m_BurstTimer += activeDt;
                unsigned budget = 64;
                while (m_BurstTimer >= m_Config.BurstInterval && budget--) {
                    m_BurstTimer -= m_Config.BurstInterval;
                    const uint32_t scaledPeriodic = static_cast<uint32_t>(std::lround(static_cast<double>(m_Config.BurstCount) * static_cast<double>(m_EmissionScale)));
                    if (m_Config.Modules.Emission && scaledPeriodic > 0u)
                        EmitBurst(scaledPeriodic, emitterWorldPos, emitterWorldRot, m_WorldScale);
                }
                m_BurstTimer = std::fmod(m_BurstTimer, m_Config.BurstInterval);
            }

            // Advanced Multi-Burst list evaluation (Unity Shuriken style)
            if (looped) {
                const unsigned loops = static_cast<unsigned>(
                    std::min(64.0, std::floor(static_cast<double>(m_EmitterTime) / m_Config.Duration)));
                processBursts(prevEmitterTime, m_Config.Duration);
                const float remainder = std::fmod(m_EmitterTime, m_Config.Duration);
                for (unsigned loop = 0; loop < loops; ++loop) {
                    for (size_t b = 0; b < m_Config.Bursts.size(); ++b) {
                        m_BurstRuntime[b].CompletedCycles = 0;
                        m_BurstRuntime[b].NextTriggerTime = m_Config.Bursts[b].Time;
                    }
                    processBursts(0, loop + 1 == loops ? remainder : m_Config.Duration);
                }
                m_EmitterTime = remainder;
            } else {
                float effectiveEnd = (!m_Config.Looping && m_Config.Duration > 0.0f) ? std::min(m_EmitterTime, m_Config.Duration) : m_EmitterTime;
                processBursts(prevEmitterTime, effectiveEnd);
            }
        }

        // Active particles simulation & lifecycle update
        uint32_t i = 0;
        auto& ages = m_Pool.GetAges();
        auto& lifetimes = m_Pool.GetLifetimes();
        auto& positions = m_Pool.GetPositions();
        auto& velocities = m_Pool.GetVelocities();
        auto& sizes = m_Pool.GetSizes();
        auto& colors = m_Pool.GetColors();
        auto& rotations = m_Pool.GetRotations();
        auto& angVels = m_Pool.GetAngularVelocities();
        auto& startSizes = m_Pool.GetStartSizes();
        auto& endSizes = m_Pool.GetEndSizes();
        const bool useFlipbook = (m_Config.Modules.TextureSheet && m_Config.TotalFrames > 1 && m_Config.TextureCols > 0 && m_Config.TextureRows > 0);
        if (useFlipbook) {
            m_Pool.EnsureUVFlipbookStorage();
        }
        glm::vec4* uvOffsetsData = m_Pool.HasUVFlipbookStorage() ? m_Pool.GetUVOffsetScales().data() : nullptr;
        glm::vec4* uvSubFramesData = m_Pool.HasUVFlipbookStorage() ? m_Pool.GetUVSubFrames().data() : nullptr;

        glm::vec3 gravityAccel = glm::vec3(0.0f, -9.81f, 0.0f) * m_Config.GravityModifier;
        glm::vec3 baseAccel = gravityAccel + (m_Config.Modules.Forces ? m_Config.ConstantAcceleration : glm::vec3(0));
        if (m_Config.Modules.Forces && m_Config.Buoyancy != 0.0f) {
            baseAccel.y += m_Config.Buoyancy;
        }

        float dragFactor = (m_Config.Drag > 0.0f) ? glm::clamp(1.0f - m_Config.Drag * dt, 0.0f, 1.0f) : 1.0f;
        uint32_t emitterQueriesUsed = 0;
        const bool simLocal = (m_Config.SimulationSpace == ParticleSimulationSpace::Local);
        const glm::quat invEmitterRot = glm::inverse(emitterWorldRot);

        if (m_Config.Modules.Forces && m_Config.VectorField.Enabled && !m_Config.VectorField.VectorFieldPath.empty()) {
            m_VectorFieldCache = ParticleVectorFieldData::AcquireCached(m_Config.VectorField.VectorFieldPath);
            m_CachedVectorFieldPath = m_Config.VectorField.VectorFieldPath;
        } else {
            m_VectorFieldCache.reset();
            m_CachedVectorFieldPath.clear();
        }

        while (i < m_Pool.GetActiveCount()) {
            const uint32_t particleUID = m_Pool.GetParticleUIDs()[i];
            ages[i] += dt;
            if (ages[i] >= lifetimes[i]) {
                // Sub-Emitter Trigger on Death
                DispatchSubEmitters(SubEmitterTrigger::Death, positions[i], velocities[i], colors[i],
                                    glm::vec3(0.0f, 1.0f, 0.0f), particleUID);
                m_Pool.Kill(i);
                continue; // Element at last slot was swapped to index i, re-evaluate index i
            }

            float t = glm::clamp(ages[i] / lifetimes[i], 0.0f, 1.0f);

            glm::vec3 particleAccel = baseAccel;

            // Environmental Wind drag force
            if (m_Config.Modules.Forces && glm::length(m_Config.Wind) > 1e-5f) {
                glm::vec3 relWind = m_Config.Wind - velocities[i];
                particleAccel += relWind * m_Config.WindInfluence;
            }
            if (m_Config.Modules.Forces && m_Config.FollowSceneWind && m_SceneWindSampler.SampleFn) {
                const glm::vec3 worldPos = simLocal
                    ? (emitterWorldPos + emitterWorldRot * (positions[i] * emitterWorldScale))
                    : positions[i];
                const glm::vec3 windWS = m_SceneWindSampler.SampleFn(m_SceneWindSampler.User, worldPos);
                const glm::vec3 windSim = simLocal ? (invEmitterRot * windWS) : windWS;
                particleAccel += (windSim - velocities[i]) * m_Config.WindInfluence;
            }

            // Force Fields (Wind, Buoyancy, Attractor, Vortex)
            if (m_Config.Modules.Forces) for (const auto& field : m_Config.ForceFields) {
                particleAccel += field.Evaluate(positions[i], velocities[i], m_TotalSimulationTime);
            }

            // Divergence-free Curl Noise turbulence
            if (m_Config.CurlNoise.Enabled) {
                particleAccel += CurlNoise::EvaluateAnimated(positions[i], m_TotalSimulationTime, m_Config.CurlNoise);
            }

            auto toSimSpace = [&](const glm::vec3& vec, bool vecIsLocal) -> glm::vec3 {
                if (vecIsLocal == simLocal) return vec;
                return vecIsLocal ? (emitterWorldRot * vec) : (invEmitterRot * vec);
            };

            if (m_Config.UseForceOverLifetime) {
                const glm::vec3 forceVec(
                    m_Config.ForceOverLifetimeX.Evaluate(t),
                    m_Config.ForceOverLifetimeY.Evaluate(t),
                    m_Config.ForceOverLifetimeZ.Evaluate(t));
                particleAccel += toSimSpace(forceVec, m_Config.ForceOverLifetimeLocalSpace);
            }

            // Kinematics integration
            velocities[i] *= dragFactor;
            velocities[i] += particleAccel * dt;

            // 3D Vector Field Advection (KTDC VFLD / .fga)
            if (m_Config.Modules.Forces && m_Config.VectorField.Enabled && m_VectorFieldCache && m_VectorFieldCache->IsValid()) {
                const bool vfLocal = m_Config.VectorField.LocalSpace;
                const glm::vec3 safeScale = glm::max(emitterWorldScale, glm::vec3(1e-5f));
                glm::vec3 samplePos = positions[i];
                if (vfLocal && !simLocal) {
                    samplePos = (invEmitterRot * (positions[i] - emitterWorldPos)) / safeScale;
                } else if (!vfLocal && simLocal) {
                    samplePos = emitterWorldPos + emitterWorldRot * (positions[i] * emitterWorldScale);
                }
                const glm::vec3 vfScale = glm::max(m_Config.VectorField.BoundsScale, glm::vec3(1e-5f));
                const glm::vec3 normPos = (samplePos - m_Config.VectorField.BoundsOffset) / vfScale;
                const glm::vec3 sampled = m_VectorFieldCache->SampleTrilinear(normPos, m_Config.VectorField.Tiled) *
                                          m_Config.VectorField.Intensity;
                const glm::vec3 vfForce = toSimSpace(sampled, vfLocal);
                const float vfTight = glm::clamp(m_Config.VectorField.Tightness, 0.0f, 1.0f);
                velocities[i] += vfForce * (1.0f - vfTight) * dt;
                velocities[i] = glm::mix(velocities[i], vfForce, vfTight);
            }

            // Speed over Lifetime curve modulation
            const glm::vec4& fracs = m_Pool.GetRandomFractions()[i];
            float speedCurveScale = 1.0f;
            if (m_Config.Modules.Speed) {
                speedCurveScale = m_Config.UseSpeedDistribution
                    ? m_Config.SpeedDistribution.Evaluate(t, fracs.y)
                    : m_Config.SpeedOverLifetime.Evaluate(t);
            }
            glm::vec3 currentVel = velocities[i] * speedCurveScale;

            if (m_Config.UseVelocityOverLifetime) {
                const glm::vec3 velVec(
                    m_Config.VelocityOverLifetimeX.Evaluate(t),
                    m_Config.VelocityOverLifetimeY.Evaluate(t),
                    m_Config.VelocityOverLifetimeZ.Evaluate(t));
                currentVel += toSimSpace(velVec, m_Config.VelocityOverLifetimeLocalSpace);
            }

            if (m_Config.OrbitalVelocityEnabled) {
                const glm::vec3 centerSim = simLocal
                    ? m_Config.OrbitalCenterOffset
                    : (emitterWorldPos + emitterWorldRot * (m_Config.OrbitalCenterOffset * emitterWorldScale));
                const glm::vec3 radialVec = positions[i] - centerSim;
                const glm::vec3 omegaSim = simLocal
                    ? m_Config.OrbitalVelocity
                    : (emitterWorldRot * m_Config.OrbitalVelocity);
                currentVel += glm::cross(omegaSim, radialVec);
                const float rLen = glm::length(radialVec);
                if (rLen > 1e-5f && m_Config.OrbitalRadialVelocity != 0.0f) {
                    currentVel += (radialVec / rLen) * m_Config.OrbitalRadialVelocity;
                }
            }

            glm::vec3 prevPos = positions[i];
            glm::vec3 nextPos = positions[i] + currentVel * dt;

            // Physics collisions
            if (m_Config.Collision.Enabled) {
                bool collided = false;
                bool killParticle = m_Config.Collision.KillOnCollision;
                const float rawRadius = (m_Config.Collision.ParticleRadius > 0.0f)
                    ? m_Config.Collision.ParticleRadius
                    : (sizes[i] * 0.5f);
                float radius = rawRadius;
                float rest = m_Config.Collision.Restitution;
                float fric = m_Config.Collision.Friction;
                float minBounce = m_Config.Collision.MinBounceSpeed;

                const bool local = m_Config.SimulationSpace == ParticleSimulationSpace::Local;
                glm::vec3 safeScale = m_WorldScale;
                for (int axis = 0; axis < 3; ++axis)
                    if (std::abs(safeScale[axis]) < 0.0001f)
                        safeScale[axis] = 0.0001f;
                const float maxScale = std::max({std::abs(safeScale.x), std::abs(safeScale.y), std::abs(safeScale.z)});
                auto collisionPrev =
                    local ? m_WorldPosition + m_WorldRotation * (prevPos * m_WorldScale) : prevPos;
                auto collisionPos =
                    local ? m_WorldPosition + m_WorldRotation * (nextPos * m_WorldScale) : nextPos;
                auto collisionVel = local ? m_WorldRotation * (velocities[i] * m_WorldScale) : velocities[i];
                if (local)
                    radius *= maxScale;
                glm::vec3 hitWorldNormal(0.0f, 1.0f, 0.0f);

                // 1. Floor plane (Floor mode)
                if (m_Config.Collision.CollisionMode == ParticleCollisionMode::Floor) {
                    ParticleCollisionPlane floorPlane(glm::vec3(0.0f, 1.0f, 0.0f), -m_Config.Collision.FloorHeight, rest, fric, m_Config.Collision.FloorKill);
                    glm::vec3 floorNormal(0.0f, 1.0f, 0.0f);
                    if (ParticleCollisionSolver::ResolvePlane(floorPlane, collisionPos, collisionVel, radius,
                                                              rest, fric, minBounce, &floorNormal)) {
                        collided = true;
                        hitWorldNormal = floorNormal;
                        if (floorPlane.KillOnCollision) killParticle = true;
                    }
                }

                // 2. Continuous swept raycast / spherecast with per-emitter & per-scene query budget (ScenePhysics)
                if ((m_Config.Collision.CollisionMode == ParticleCollisionMode::ScenePhysics || m_Config.Collision.WorldRaycast) && m_Config.Collision.WorldRaycast) {
                    const bool withinEmitterBudget = (emitterQueriesUsed < m_Config.Collision.MaxQueriesPerTick);
                    const bool withinSceneBudget =
                        (m_SceneQueryBudgetRemaining == nullptr) || (*m_SceneQueryBudgetRemaining > 0u);
                    if (withinEmitterBudget && withinSceneBudget) {
                        ++emitterQueriesUsed;
                        if (m_SceneQueryBudgetRemaining != nullptr) {
                            --(*m_SceneQueryBudgetRemaining);
                        }
                        glm::vec3 rayNormal(0.0f, 1.0f, 0.0f);
                        if (ParticleCollisionSolver::ResolveRaycast(m_Config.Collision.WorldRaycast,
                                                                    collisionPrev, collisionPos, collisionVel,
                                                                    radius, rest, fric, minBounce, &rayNormal)) {
                            collided = true;
                            hitWorldNormal = rayNormal;
                        }
                    } else {
                        ++m_DroppedCollisionQueries;
                        if (m_SceneDroppedQueries != nullptr) {
                            ++(*m_SceneDroppedQueries);
                        }
                    }
                }

                // 3. Authored Collision Primitives (Planes, Boxes, Spheres) in local or world space
                if (m_Config.Collision.CollisionMode == ParticleCollisionMode::PlanesAndBoxes) {
                    const bool evalLocal = m_Config.Collision.PrimitivesInLocalSpace;
                    glm::vec3 evalPos = evalLocal
                        ? (local ? nextPos : glm::inverse(m_WorldRotation) * (collisionPos - m_WorldPosition) / safeScale)
                        : collisionPos;
                    glm::vec3 evalVel = evalLocal
                        ? (local ? velocities[i] : glm::inverse(m_WorldRotation) * collisionVel / safeScale)
                        : collisionVel;
                    const float evalRadius = evalLocal ? rawRadius : radius;
                    bool primCollided = false;
                    glm::vec3 primNormal(0.0f, 1.0f, 0.0f);

                    for (const auto& plane : m_Config.Collision.Planes) {
                        glm::vec3 n(0.0f, 1.0f, 0.0f);
                        if (ParticleCollisionSolver::ResolvePlane(plane, evalPos, evalVel, evalRadius,
                                                                  rest, fric, minBounce, &n)) {
                            primCollided = true;
                            primNormal = n;
                            if (plane.KillOnCollision) {
                                killParticle = true;
                                break;
                            }
                        }
                    }

                    if (!killParticle) {
                        for (const auto& box : m_Config.Collision.Boxes) {
                            glm::vec3 n(0.0f, 1.0f, 0.0f);
                            if (ParticleCollisionSolver::ResolveBox(box, evalPos, evalVel, evalRadius, rest,
                                                                    fric, minBounce, &n)) {
                                primCollided = true;
                                primNormal = n;
                                if (box.KillOnCollision) {
                                    killParticle = true;
                                    break;
                                }
                            }
                        }
                    }

                    if (!killParticle) {
                        for (const auto& sphere : m_Config.Collision.Spheres) {
                            glm::vec3 n(0.0f, 1.0f, 0.0f);
                            if (ParticleCollisionSolver::ResolveSphere(sphere, evalPos, evalVel, evalRadius, rest,
                                                                       fric, minBounce, &n)) {
                                primCollided = true;
                                primNormal = n;
                                if (sphere.KillOnCollision) {
                                    killParticle = true;
                                    break;
                                }
                            }
                        }
                    }

                    if (primCollided) {
                        collided = true;
                        collisionPos = evalLocal
                            ? (m_WorldPosition + m_WorldRotation * (evalPos * m_WorldScale))
                            : evalPos;
                        collisionVel = evalLocal
                            ? (m_WorldRotation * (evalVel * m_WorldScale))
                            : evalVel;
                        hitWorldNormal = evalLocal
                            ? (glm::length(m_WorldRotation * primNormal) > 1e-5f
                                   ? glm::normalize(m_WorldRotation * primNormal)
                                   : glm::vec3(0.0f, 1.0f, 0.0f))
                            : primNormal;
                    }
                }

                if (collided) {
                    m_LastCollisionWorldPos = collisionPos;
                    m_HasLastCollisionWorldPos = true;
                    nextPos =
                        local ? glm::inverse(m_WorldRotation) * (collisionPos - m_WorldPosition) / safeScale
                              : collisionPos;
                    velocities[i] =
                        local ? glm::inverse(m_WorldRotation) * collisionVel / safeScale : collisionVel;
                    const glm::vec3 simNormal = local
                        ? (glm::length(glm::inverse(m_WorldRotation) * hitWorldNormal) > 1e-5f
                               ? glm::normalize(glm::inverse(m_WorldRotation) * hitWorldNormal)
                               : glm::vec3(0.0f, 1.0f, 0.0f))
                        : hitWorldNormal;
                    m_CollisionCount++;
                    // Sub-Emitter Trigger on Collision
                    DispatchSubEmitters(SubEmitterTrigger::Collision, nextPos, velocities[i], colors[i],
                                        simNormal, particleUID);

                    if (killParticle) {
                        m_Pool.Kill(i);
                        continue;
                    }
                }
            }

            positions[i] = nextPos;
            if (m_Config.Modules.Rotation) {
                rotations[i] += angVels[i] * dt;
                if (m_Pool.Has3DTransformStorage()) {
                    const auto& has3D = m_Pool.GetHas3DTransforms();
                    if (i < has3D.size() && has3D[i] != 0u) {
                        const glm::vec3& av3 = m_Pool.GetAngularVelocities3D()[i];
                        const float avLenSq = glm::dot(av3, av3);
                        if (avLenSq > 1e-10f) {
                            const float avLen = std::sqrt(avLenSq);
                            const glm::quat dq = glm::angleAxis(avLen * dt, av3 / avLen);
                            auto& orientations3D = m_Pool.GetOrientations3D();
                            orientations3D[i] = glm::normalize(dq * orientations3D[i]);
                        }
                    }
                }
            }

            // Size & Color curves evaluation
            const glm::vec4& evalFracs = m_Pool.GetRandomFractions()[i];
            float curveSize = m_Config.UseSizeDistribution
                ? m_Config.SizeDistribution.Evaluate(t, evalFracs.x)
                : m_Config.SizeOverLifetime.Evaluate(t);
            sizes[i] = m_Config.Modules.Size ? glm::mix(startSizes[i], endSizes[i], t) * curveSize : startSizes[i];

            const glm::vec4 evalColor = m_Config.UseLinearColorGradient
                ? m_Config.LinearColorGradient.EvaluateLinear(t)
                : m_Config.ColorOverLifetime.Evaluate(t);
            const glm::vec4 colorMul = m_Pool.HasColorMultiplierStorage()
                ? m_Pool.GetColorMultipliers()[i]
                : glm::vec4(1.0f);
            colors[i] = m_Config.StartColor * (m_Config.Modules.Color ? evalColor : glm::vec4(1)) * colorMul;
            const float evalAlpha = m_Config.UseAlphaDistribution
                ? m_Config.AlphaDistribution.Evaluate(t, evalFracs.z)
                : m_Config.AlphaOverLifetime.Evaluate(t);
            if (m_Config.Modules.Alpha) colors[i].a *= evalAlpha;

            // Flipbook UV frame interpolation & sub-frame blending
            float lightingFlag = m_Config.LightingEnabled ? 1.0f : 0.0f;
            if (useFlipbook && uvOffsetsData && uvSubFramesData) {
                const float rawProgress = t * m_Config.AnimationCycles;
                uint32_t frameA = 0;
                uint32_t frameB = 0;
                float subFrameBlend = 0.0f;

                if (m_Config.FlipbookLoopMode == ParticleFlipbookLoopMode::Clamp) {
                    const float clamped = std::clamp(rawProgress, 0.0f, 1.0f);
                    const float continuousFrame = clamped * static_cast<float>(m_Config.TotalFrames - 1u);
                    frameA = std::min(static_cast<uint32_t>(continuousFrame), m_Config.TotalFrames - 1u);
                    frameB = std::min(frameA + 1u, m_Config.TotalFrames - 1u);
                    subFrameBlend = (frameA == frameB) ? 0.0f : (continuousFrame - static_cast<float>(frameA));
                } else {
                    float cycleProgress = std::fmod(rawProgress, 1.0f);
                    if (cycleProgress < 0.0f) cycleProgress += 1.0f;
                    const float continuousFrame = cycleProgress * static_cast<float>(m_Config.TotalFrames);
                    frameA = std::min(static_cast<uint32_t>(continuousFrame), m_Config.TotalFrames - 1u);
                    frameB = (frameA + 1u) % m_Config.TotalFrames;
                    subFrameBlend = continuousFrame - static_cast<float>(frameA);
                }

                uint32_t colA = frameA % m_Config.TextureCols;
                uint32_t rowA = frameA / m_Config.TextureCols;

                float scaleU = 1.0f / static_cast<float>(m_Config.TextureCols);
                float scaleV = 1.0f / static_cast<float>(m_Config.TextureRows);
                uvOffsetsData[i] = glm::vec4(colA * scaleU, rowA * scaleV, scaleU, scaleV);

                if (m_Config.SubFrameBlending) {
                    uint32_t colB = frameB % m_Config.TextureCols;
                    uint32_t rowB = frameB / m_Config.TextureCols;
                    uvSubFramesData[i] = glm::vec4(colB * scaleU, rowB * scaleV, subFrameBlend, lightingFlag);
                } else {
                    uvSubFramesData[i] = glm::vec4(colA * scaleU, rowA * scaleV, 0.0f, lightingFlag);
                }
            } else if (uvOffsetsData && uvSubFramesData) {
                uvOffsetsData[i] = glm::vec4(0, 0, 1, 1);
                uvSubFramesData[i] = glm::vec4(0.0f, 0.0f, 0.0f, lightingFlag);
            }

            ++i;
        }

        m_CollisionQueriesUsedThisTick = emitterQueriesUsed;
        m_PrevWorldPosition = emitterWorldPos;
        m_PrevWorldRotation = emitterWorldRot;
        m_PrevWorldScale = emitterWorldScale;
        m_HasPrevWorldTransform = true;

        // Propagate simulation update to child sub-emitters
        for (auto& [name, child] : m_ChildSystems) {
            if (child) {
                child->Update(dt, emitterWorldPos, emitterWorldRot, emitterWorldScale);
            }
        }
    }

}
