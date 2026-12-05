#include <Kite/ParticlePool.hpp>
#include <Kite/MemoryTelemetry.hpp>

namespace Kite {

    ParticlePool::ParticlePool(uint32_t capacity) {
        Allocate(capacity);
    }

    ParticlePool::~ParticlePool() {
        if (m_TrackedMemoryBytes > 0) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXPools, m_TrackedMemoryBytes);
            m_TrackedMemoryBytes = 0;
        }
    }

    ParticlePool::ParticlePool(const ParticlePool& other)
        : m_Capacity(other.m_Capacity),
          m_ActiveCount(other.m_ActiveCount),
          m_NextParticleUID(other.m_NextParticleUID),
          m_TrackedMemoryBytes(0),
          m_HasUVFlipbookStorage(other.m_HasUVFlipbookStorage),
          m_HasColorMultiplierStorage(other.m_HasColorMultiplierStorage),
          m_HasCustomDataStorage(other.m_HasCustomDataStorage),
          m_Has3DTransformStorage(other.m_Has3DTransformStorage),
          m_Positions(other.m_Positions),
          m_Velocities(other.m_Velocities),
          m_Accelerations(other.m_Accelerations),
          m_Colors(other.m_Colors),
          m_Sizes(other.m_Sizes),
          m_Rotations(other.m_Rotations),
          m_AngularVelocities(other.m_AngularVelocities),
          m_Ages(other.m_Ages),
          m_Lifetimes(other.m_Lifetimes),
          m_StartColors(other.m_StartColors),
          m_EndColors(other.m_EndColors),
          m_StartSizes(other.m_StartSizes),
          m_EndSizes(other.m_EndSizes),
          m_CustomFlags(other.m_CustomFlags),
          m_ParticleUIDs(other.m_ParticleUIDs),
          m_RandomFractions(other.m_RandomFractions),
          m_UVOffsetScales(other.m_UVOffsetScales),
          m_UVSubFrames(other.m_UVSubFrames),
          m_ColorMultipliers(other.m_ColorMultipliers),
          m_CustomData(other.m_CustomData),
          m_Scale3D(other.m_Scale3D),
          m_Orientations3D(other.m_Orientations3D),
          m_AngularVelocities3D(other.m_AngularVelocities3D),
          m_Has3DTransforms(other.m_Has3DTransforms) {
        SyncMemoryTelemetry();
    }

    ParticlePool& ParticlePool::operator=(const ParticlePool& other) {
        if (this == &other) return *this;
        m_Capacity = other.m_Capacity;
        m_ActiveCount = other.m_ActiveCount;
        m_NextParticleUID = other.m_NextParticleUID;
        m_HasUVFlipbookStorage = other.m_HasUVFlipbookStorage;
        m_HasColorMultiplierStorage = other.m_HasColorMultiplierStorage;
        m_HasCustomDataStorage = other.m_HasCustomDataStorage;
        m_Has3DTransformStorage = other.m_Has3DTransformStorage;
        m_Positions = other.m_Positions;
        m_Velocities = other.m_Velocities;
        m_Accelerations = other.m_Accelerations;
        m_Colors = other.m_Colors;
        m_Sizes = other.m_Sizes;
        m_Rotations = other.m_Rotations;
        m_AngularVelocities = other.m_AngularVelocities;
        m_Ages = other.m_Ages;
        m_Lifetimes = other.m_Lifetimes;
        m_StartColors = other.m_StartColors;
        m_EndColors = other.m_EndColors;
        m_StartSizes = other.m_StartSizes;
        m_EndSizes = other.m_EndSizes;
        m_CustomFlags = other.m_CustomFlags;
        m_ParticleUIDs = other.m_ParticleUIDs;
        m_RandomFractions = other.m_RandomFractions;
        m_UVOffsetScales = other.m_UVOffsetScales;
        m_UVSubFrames = other.m_UVSubFrames;
        m_ColorMultipliers = other.m_ColorMultipliers;
        m_CustomData = other.m_CustomData;
        m_Scale3D = other.m_Scale3D;
        m_Orientations3D = other.m_Orientations3D;
        m_AngularVelocities3D = other.m_AngularVelocities3D;
        m_Has3DTransforms = other.m_Has3DTransforms;
        SyncMemoryTelemetry();
        return *this;
    }

    ParticlePool::ParticlePool(ParticlePool&& other) noexcept
        : m_Capacity(other.m_Capacity),
          m_ActiveCount(other.m_ActiveCount),
          m_NextParticleUID(other.m_NextParticleUID),
          m_TrackedMemoryBytes(other.m_TrackedMemoryBytes),
          m_HasUVFlipbookStorage(other.m_HasUVFlipbookStorage),
          m_HasColorMultiplierStorage(other.m_HasColorMultiplierStorage),
          m_HasCustomDataStorage(other.m_HasCustomDataStorage),
          m_Has3DTransformStorage(other.m_Has3DTransformStorage),
          m_Positions(std::move(other.m_Positions)),
          m_Velocities(std::move(other.m_Velocities)),
          m_Accelerations(std::move(other.m_Accelerations)),
          m_Colors(std::move(other.m_Colors)),
          m_Sizes(std::move(other.m_Sizes)),
          m_Rotations(std::move(other.m_Rotations)),
          m_AngularVelocities(std::move(other.m_AngularVelocities)),
          m_Ages(std::move(other.m_Ages)),
          m_Lifetimes(std::move(other.m_Lifetimes)),
          m_StartColors(std::move(other.m_StartColors)),
          m_EndColors(std::move(other.m_EndColors)),
          m_StartSizes(std::move(other.m_StartSizes)),
          m_EndSizes(std::move(other.m_EndSizes)),
          m_CustomFlags(std::move(other.m_CustomFlags)),
          m_ParticleUIDs(std::move(other.m_ParticleUIDs)),
          m_RandomFractions(std::move(other.m_RandomFractions)),
          m_UVOffsetScales(std::move(other.m_UVOffsetScales)),
          m_UVSubFrames(std::move(other.m_UVSubFrames)),
          m_ColorMultipliers(std::move(other.m_ColorMultipliers)),
          m_CustomData(std::move(other.m_CustomData)),
          m_Scale3D(std::move(other.m_Scale3D)),
          m_Orientations3D(std::move(other.m_Orientations3D)),
          m_AngularVelocities3D(std::move(other.m_AngularVelocities3D)),
          m_Has3DTransforms(std::move(other.m_Has3DTransforms)) {
        other.m_TrackedMemoryBytes = 0;
        other.m_Capacity = 0;
        other.m_ActiveCount = 0;
        other.m_HasUVFlipbookStorage = false;
        other.m_HasColorMultiplierStorage = false;
        other.m_HasCustomDataStorage = false;
        other.m_Has3DTransformStorage = false;
    }

    ParticlePool& ParticlePool::operator=(ParticlePool&& other) noexcept {
        if (this == &other) return *this;
        if (m_TrackedMemoryBytes > 0) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXPools, m_TrackedMemoryBytes);
        }
        m_Capacity = other.m_Capacity;
        m_ActiveCount = other.m_ActiveCount;
        m_NextParticleUID = other.m_NextParticleUID;
        m_TrackedMemoryBytes = other.m_TrackedMemoryBytes;
        m_HasUVFlipbookStorage = other.m_HasUVFlipbookStorage;
        m_HasColorMultiplierStorage = other.m_HasColorMultiplierStorage;
        m_HasCustomDataStorage = other.m_HasCustomDataStorage;
        m_Has3DTransformStorage = other.m_Has3DTransformStorage;
        m_Positions = std::move(other.m_Positions);
        m_Velocities = std::move(other.m_Velocities);
        m_Accelerations = std::move(other.m_Accelerations);
        m_Colors = std::move(other.m_Colors);
        m_Sizes = std::move(other.m_Sizes);
        m_Rotations = std::move(other.m_Rotations);
        m_AngularVelocities = std::move(other.m_AngularVelocities);
        m_Ages = std::move(other.m_Ages);
        m_Lifetimes = std::move(other.m_Lifetimes);
        m_StartColors = std::move(other.m_StartColors);
        m_EndColors = std::move(other.m_EndColors);
        m_StartSizes = std::move(other.m_StartSizes);
        m_EndSizes = std::move(other.m_EndSizes);
        m_CustomFlags = std::move(other.m_CustomFlags);
        m_ParticleUIDs = std::move(other.m_ParticleUIDs);
        m_RandomFractions = std::move(other.m_RandomFractions);
        m_UVOffsetScales = std::move(other.m_UVOffsetScales);
        m_UVSubFrames = std::move(other.m_UVSubFrames);
        m_ColorMultipliers = std::move(other.m_ColorMultipliers);
        m_CustomData = std::move(other.m_CustomData);
        m_Scale3D = std::move(other.m_Scale3D);
        m_Orientations3D = std::move(other.m_Orientations3D);
        m_AngularVelocities3D = std::move(other.m_AngularVelocities3D);
        m_Has3DTransforms = std::move(other.m_Has3DTransforms);
        other.m_TrackedMemoryBytes = 0;
        other.m_Capacity = 0;
        other.m_ActiveCount = 0;
        other.m_HasUVFlipbookStorage = false;
        other.m_HasColorMultiplierStorage = false;
        other.m_HasCustomDataStorage = false;
        other.m_Has3DTransformStorage = false;
        return *this;
    }

    void ParticlePool::SyncMemoryTelemetry() {
        const uint64_t newBytes = GetMemoryUsageBytes();
        if (newBytes != m_TrackedMemoryBytes) {
            auto& memReg = MemoryTelemetryRegistry::Get();
            if (m_TrackedMemoryBytes > 0) {
                memReg.RecordFree(MemoryDomain::VFXPools, m_TrackedMemoryBytes);
            }
            if (newBytes > 0) {
                memReg.RecordAlloc(MemoryDomain::VFXPools, newBytes);
            }
            m_TrackedMemoryBytes = newBytes;
        }
    }

    void ParticlePool::Allocate(uint32_t capacity) {
        m_Capacity = capacity;
        m_ActiveCount = 0;
        m_NextParticleUID = 1;

        m_Positions.assign(capacity, glm::vec3(0.0f));
        m_Velocities.assign(capacity, glm::vec3(0.0f));
        m_Accelerations.assign(capacity, glm::vec3(0.0f));
        m_Colors.assign(capacity, glm::vec4(1.0f));
        m_Sizes.assign(capacity, 1.0f);
        m_Rotations.assign(capacity, 0.0f);
        m_AngularVelocities.assign(capacity, 0.0f);
        m_Ages.assign(capacity, 0.0f);
        m_Lifetimes.assign(capacity, 1.0f);
        m_StartColors.assign(capacity, glm::vec4(1.0f));
        m_EndColors.assign(capacity, glm::vec4(1.0f));
        m_StartSizes.assign(capacity, 1.0f);
        m_EndSizes.assign(capacity, 1.0f);
        m_CustomFlags.assign(capacity, 0);
        m_ParticleUIDs.assign(capacity, 0);
        m_RandomFractions.assign(capacity, glm::vec4(0.0f));

        // Reset optional blocks so standard 2D billboards do not pay unused channel costs.
        std::vector<glm::vec4>().swap(m_UVOffsetScales);
        std::vector<glm::vec4>().swap(m_UVSubFrames);
        std::vector<glm::vec4>().swap(m_ColorMultipliers);
        std::vector<glm::vec4>().swap(m_CustomData);
        std::vector<glm::vec3>().swap(m_Scale3D);
        std::vector<glm::quat>().swap(m_Orientations3D);
        std::vector<glm::vec3>().swap(m_AngularVelocities3D);
        std::vector<uint8_t>().swap(m_Has3DTransforms);
        m_HasUVFlipbookStorage = false;
        m_HasColorMultiplierStorage = false;
        m_HasCustomDataStorage = false;
        m_Has3DTransformStorage = false;

        SyncMemoryTelemetry();
    }

    void ParticlePool::EnsureUVFlipbookStorage() {
        if (m_HasUVFlipbookStorage) return;
        m_UVOffsetScales.resize(m_Capacity, glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));
        m_UVSubFrames.resize(m_Capacity, glm::vec4(0.0f));
        m_HasUVFlipbookStorage = true;
        SyncMemoryTelemetry();
    }

    void ParticlePool::EnsureColorMultiplierStorage() {
        if (m_HasColorMultiplierStorage) return;
        m_ColorMultipliers.resize(m_Capacity, glm::vec4(1.0f));
        m_HasColorMultiplierStorage = true;
        SyncMemoryTelemetry();
    }

    void ParticlePool::EnsureCustomDataStorage() {
        if (m_HasCustomDataStorage) return;
        m_CustomData.resize(m_Capacity, glm::vec4(0.0f));
        m_HasCustomDataStorage = true;
        SyncMemoryTelemetry();
    }

    void ParticlePool::Ensure3DTransformStorage() {
        if (m_Has3DTransformStorage) return;
        m_Scale3D.resize(m_Capacity, glm::vec3(1.0f));
        m_Orientations3D.resize(m_Capacity, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        m_AngularVelocities3D.resize(m_Capacity, glm::vec3(0.0f));
        m_Has3DTransforms.resize(m_Capacity, 0u);
        m_Has3DTransformStorage = true;
        SyncMemoryTelemetry();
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
        m_CustomFlags[idx] = data.CustomFlags;

        if (!m_HasUVFlipbookStorage &&
            (data.UVOffsetScale != glm::vec4(0.0f, 0.0f, 1.0f, 1.0f) || data.UVSubFrame != glm::vec4(0.0f))) {
            EnsureUVFlipbookStorage();
        }
        if (m_HasUVFlipbookStorage) {
            m_UVOffsetScales[idx] = data.UVOffsetScale;
            m_UVSubFrames[idx] = data.UVSubFrame;
        }

        if (!m_HasColorMultiplierStorage && data.ColorMultiplier != glm::vec4(1.0f)) {
            EnsureColorMultiplierStorage();
        }
        if (m_HasColorMultiplierStorage) {
            m_ColorMultipliers[idx] = data.ColorMultiplier;
        }

        const uint32_t uid = (data.ParticleUID != 0) ? data.ParticleUID : m_NextParticleUID++;
        if (uid >= m_NextParticleUID) {
            m_NextParticleUID = uid + 1u;
        }
        m_ParticleUIDs[idx] = uid;
        m_RandomFractions[idx] = data.RandomFractions;

        if (!m_HasCustomDataStorage && data.CustomData != glm::vec4(0.0f)) {
            EnsureCustomDataStorage();
        }
        if (m_HasCustomDataStorage) {
            m_CustomData[idx] = data.CustomData;
        }

        const bool nonDefault3D = data.Has3DTransform ||
                                  data.Scale3D != glm::vec3(1.0f) ||
                                  data.AngularVelocity3D != glm::vec3(0.0f) ||
                                  data.Orientation3D != glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        if (!m_Has3DTransformStorage && nonDefault3D) {
            Ensure3DTransformStorage();
        }
        if (m_Has3DTransformStorage) {
            m_Scale3D[idx] = data.Scale3D;
            m_Orientations3D[idx] = data.Orientation3D;
            m_AngularVelocities3D[idx] = data.AngularVelocity3D;
            m_Has3DTransforms[idx] = data.Has3DTransform ? 1u : 0u;
        }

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
            m_StartColors[index] = m_StartColors[lastIdx];
            m_EndColors[index] = m_EndColors[lastIdx];
            m_StartSizes[index] = m_StartSizes[lastIdx];
            m_EndSizes[index] = m_EndSizes[lastIdx];
            m_CustomFlags[index] = m_CustomFlags[lastIdx];
            m_ParticleUIDs[index] = m_ParticleUIDs[lastIdx];
            m_RandomFractions[index] = m_RandomFractions[lastIdx];

            if (m_HasUVFlipbookStorage) {
                m_UVOffsetScales[index] = m_UVOffsetScales[lastIdx];
                m_UVSubFrames[index] = m_UVSubFrames[lastIdx];
            }
            if (m_HasColorMultiplierStorage) {
                m_ColorMultipliers[index] = m_ColorMultipliers[lastIdx];
            }
            if (m_HasCustomDataStorage) {
                m_CustomData[index] = m_CustomData[lastIdx];
            }
            if (m_Has3DTransformStorage) {
                m_Scale3D[index] = m_Scale3D[lastIdx];
                m_Orientations3D[index] = m_Orientations3D[lastIdx];
                m_AngularVelocities3D[index] = m_AngularVelocities3D[lastIdx];
                m_Has3DTransforms[index] = m_Has3DTransforms[lastIdx];
            }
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
