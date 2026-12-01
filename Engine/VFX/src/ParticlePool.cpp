#include <Kite/ParticlePool.hpp>

namespace Kite {

    ParticlePool::ParticlePool(uint32_t capacity) {
        Allocate(capacity);
    }

    void ParticlePool::Allocate(uint32_t capacity) {
        m_Capacity = capacity;
        m_ActiveCount = 0;
        m_NextParticleUID = 1;

        m_Positions.resize(capacity, glm::vec3(0.0f));
        m_Velocities.resize(capacity, glm::vec3(0.0f));
        m_Accelerations.resize(capacity, glm::vec3(0.0f));
        m_Colors.resize(capacity, glm::vec4(1.0f));
        m_Sizes.resize(capacity, 1.0f);
        m_Rotations.resize(capacity, 0.0f);
        m_AngularVelocities.resize(capacity, 0.0f);
        m_Ages.resize(capacity, 0.0f);
        m_Lifetimes.resize(capacity, 1.0f);
        m_UVOffsetScales.resize(capacity, glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));
        m_UVSubFrames.resize(capacity, glm::vec4(0.0f));
        m_StartColors.resize(capacity, glm::vec4(1.0f));
        m_EndColors.resize(capacity, glm::vec4(1.0f));
        m_StartSizes.resize(capacity, 1.0f);
        m_EndSizes.resize(capacity, 1.0f);
        m_CustomFlags.resize(capacity, 0);
        m_ColorMultipliers.resize(capacity, glm::vec4(1));
        m_ParticleUIDs.resize(capacity, 0);
        m_RandomFractions.resize(capacity, glm::vec4(0.0f));
        m_CustomData.resize(capacity, glm::vec4(0.0f));
        m_Scale3D.resize(capacity, glm::vec3(1.0f));
        m_Orientations3D.resize(capacity, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        m_AngularVelocities3D.resize(capacity, glm::vec3(0.0f));
        m_Has3DTransforms.resize(capacity, 0u);
    }

    void ParticlePool::Reset() {
        m_ActiveCount = 0;
        m_NextParticleUID = 1;
    }

    uint32_t ParticlePool::Spawn(const ParticleSpawnData& data) {
        if (m_ActiveCount >= m_Capacity) {
            return INVALID_INDEX;
        }

        uint32_t idx = m_ActiveCount++;
        m_Positions[idx] = data.Position;
        m_Velocities[idx] = data.Velocity;
        m_Accelerations[idx] = data.Acceleration;
        m_Sizes[idx] = data.StartSize;
        m_StartSizes[idx] = data.StartSize;
        m_EndSizes[idx] = data.EndSize;
        m_Colors[idx] = data.StartColor;
        m_StartColors[idx] = data.StartColor;
        m_EndColors[idx] = data.EndColor;
        m_Rotations[idx] = data.StartRotation;
        m_AngularVelocities[idx] = data.AngularVelocity;
        m_Ages[idx] = 0.0f;
        m_Lifetimes[idx] = (data.Lifetime > 0.0001f) ? data.Lifetime : 1.0f;
        m_UVOffsetScales[idx] = data.UVOffsetScale;
        m_UVSubFrames[idx] = data.UVSubFrame;
        m_CustomFlags[idx] = data.CustomFlags;
        m_ColorMultipliers[idx] = data.ColorMultiplier;
        const uint32_t uid = (data.ParticleUID != 0) ? data.ParticleUID : m_NextParticleUID++;
        if (uid >= m_NextParticleUID) {
            m_NextParticleUID = uid + 1u;
        }
        m_ParticleUIDs[idx] = uid;
        m_RandomFractions[idx] = data.RandomFractions;
        m_CustomData[idx] = data.CustomData;
        m_Scale3D[idx] = data.Scale3D;
        m_Orientations3D[idx] = data.Orientation3D;
        m_AngularVelocities3D[idx] = data.AngularVelocity3D;
        m_Has3DTransforms[idx] = data.Has3DTransform ? 1u : 0u;

        return idx;
    }

    void ParticlePool::Kill(uint32_t index) {
        if (index >= m_ActiveCount || m_ActiveCount == 0) {
            return;
        }

        uint32_t lastIdx = m_ActiveCount - 1;
        if (index != lastIdx) {
            m_Positions[index] = m_Positions[lastIdx];
            m_Velocities[index] = m_Velocities[lastIdx];
            m_Accelerations[index] = m_Accelerations[lastIdx];
            m_Colors[index] = m_Colors[lastIdx];
            m_Sizes[index] = m_Sizes[lastIdx];
            m_Rotations[index] = m_Rotations[lastIdx];
            m_AngularVelocities[index] = m_AngularVelocities[lastIdx];
            m_Ages[index] = m_Ages[lastIdx];
            m_Lifetimes[index] = m_Lifetimes[lastIdx];
            m_UVOffsetScales[index] = m_UVOffsetScales[lastIdx];
            m_UVSubFrames[index] = m_UVSubFrames[lastIdx];
            m_StartColors[index] = m_StartColors[lastIdx];
            m_EndColors[index] = m_EndColors[lastIdx];
            m_StartSizes[index] = m_StartSizes[lastIdx];
            m_EndSizes[index] = m_EndSizes[lastIdx];
            m_CustomFlags[index] = m_CustomFlags[lastIdx];
            m_ColorMultipliers[index] = m_ColorMultipliers[lastIdx];
            m_ParticleUIDs[index] = m_ParticleUIDs[lastIdx];
            m_RandomFractions[index] = m_RandomFractions[lastIdx];
            m_CustomData[index] = m_CustomData[lastIdx];
            m_Scale3D[index] = m_Scale3D[lastIdx];
            m_Orientations3D[index] = m_Orientations3D[lastIdx];
            m_AngularVelocities3D[index] = m_AngularVelocities3D[lastIdx];
            m_Has3DTransforms[index] = m_Has3DTransforms[lastIdx];
        }

        --m_ActiveCount;
    }

    uint64_t ParticlePool::GetMemoryUsageBytes() const {
        uint64_t bytes = 0ull;
        auto addVec = [&](const auto& vec) {
            bytes += static_cast<uint64_t>(vec.capacity()) * sizeof(typename std::decay_t<decltype(vec)>::value_type);
        };
        addVec(m_Positions);
        addVec(m_Velocities);
        addVec(m_Accelerations);
        addVec(m_Colors);
        addVec(m_Sizes);
        addVec(m_Rotations);
        addVec(m_AngularVelocities);
        addVec(m_Ages);
        addVec(m_Lifetimes);
        addVec(m_UVOffsetScales);
        addVec(m_UVSubFrames);
        addVec(m_StartColors);
        addVec(m_EndColors);
        addVec(m_ColorMultipliers);
        addVec(m_StartSizes);
        addVec(m_EndSizes);
        addVec(m_CustomFlags);
        addVec(m_ParticleUIDs);
        addVec(m_RandomFractions);
        addVec(m_CustomData);
        addVec(m_Scale3D);
        addVec(m_Orientations3D);
        addVec(m_AngularVelocities3D);
        addVec(m_Has3DTransforms);
        return bytes;
    }

}
