#pragma once

#include <Kite/Export.hpp>
#include <Kite/VFXCommon.hpp>
#include <glm/gtc/quaternion.hpp>
#include <vector>
#include <cstdint>

namespace Kite {

    struct ParticleSpawnData {
        glm::vec3 Position = glm::vec3(0.0f);
        glm::vec3 Velocity = glm::vec3(0.0f);
        glm::vec3 Acceleration = glm::vec3(0.0f);
        float StartSize = 1.0f;
        float EndSize = 1.0f;
        glm::vec4 StartColor = glm::vec4(1.0f);
        glm::vec4 EndColor = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
        float StartRotation = 0.0f;
        float AngularVelocity = 0.0f;
        float Lifetime = 1.0f;
        glm::vec4 UVOffsetScale = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
        glm::vec4 UVSubFrame = glm::vec4(0.0f);
        glm::vec4 ColorMultiplier{1.0f};
        uint32_t CustomFlags = 0;
        uint32_t ParticleUID = 0;
        glm::vec4 RandomFractions{0.0f};
        glm::vec4 CustomData{0.0f};
        glm::vec3 Scale3D{1.0f, 1.0f, 1.0f};
        glm::quat Orientation3D{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 AngularVelocity3D{0.0f, 0.0f, 0.0f};
        bool Has3DTransform = false;
    };

    class ParticlePool {
    public:
        static constexpr uint32_t INVALID_INDEX = 0xFFFFFFFF;

        KITE_API explicit ParticlePool(uint32_t capacity = 10000);
        KITE_API ~ParticlePool();
        KITE_API ParticlePool(const ParticlePool& other);
        KITE_API ParticlePool& operator=(const ParticlePool& other);
        KITE_API ParticlePool(ParticlePool&& other) noexcept;
        KITE_API ParticlePool& operator=(ParticlePool&& other) noexcept;

        KITE_API void Allocate(uint32_t capacity);
        KITE_API void Reset();

        // Spawns a particle into the pool. Returns index, or INVALID_INDEX if full.
        KITE_API uint32_t Spawn(const ParticleSpawnData& data);

        // Kills particle at index by swapping with the last active particle (O(1)).
        KITE_API void Kill(uint32_t index);

        uint32_t GetActiveCount() const { return m_ActiveCount; }
        uint32_t GetCapacity() const { return m_Capacity; }
        bool IsFull() const { return m_ActiveCount >= m_Capacity; }
        bool IsEmpty() const { return m_ActiveCount == 0; }
        KITE_API uint64_t GetMemoryUsageBytes() const;

        bool HasUVFlipbookStorage() const { return m_HasUVFlipbookStorage; }
        bool HasColorMultiplierStorage() const { return m_HasColorMultiplierStorage; }
        bool HasCustomDataStorage() const { return m_HasCustomDataStorage; }
        bool Has3DTransformStorage() const { return m_Has3DTransformStorage; }

        KITE_API void EnsureUVFlipbookStorage();
        KITE_API void EnsureColorMultiplierStorage();
        KITE_API void EnsureCustomDataStorage();
        KITE_API void Ensure3DTransformStorage();

        // Contiguous SoA data buffers for cache-friendly SIMD operations & GPU streaming
        std::vector<glm::vec3>& GetPositions() { return m_Positions; }
        const std::vector<glm::vec3>& GetPositions() const { return m_Positions; }

        std::vector<glm::vec3>& GetVelocities() { return m_Velocities; }
        const std::vector<glm::vec3>& GetVelocities() const { return m_Velocities; }

        std::vector<glm::vec3>& GetAccelerations() { return m_Accelerations; }
        const std::vector<glm::vec3>& GetAccelerations() const { return m_Accelerations; }

        std::vector<glm::vec4>& GetColors() { return m_Colors; }
        const std::vector<glm::vec4>& GetColors() const { return m_Colors; }

        std::vector<float>& GetSizes() { return m_Sizes; }
        const std::vector<float>& GetSizes() const { return m_Sizes; }

        std::vector<float>& GetRotations() { return m_Rotations; }
        const std::vector<float>& GetRotations() const { return m_Rotations; }

        std::vector<float>& GetAngularVelocities() { return m_AngularVelocities; }
        const std::vector<float>& GetAngularVelocities() const { return m_AngularVelocities; }

        std::vector<float>& GetAges() { return m_Ages; }
        const std::vector<float>& GetAges() const { return m_Ages; }

        std::vector<float>& GetLifetimes() { return m_Lifetimes; }
        const std::vector<float>& GetLifetimes() const { return m_Lifetimes; }

        std::vector<glm::vec4>& GetUVOffsetScales() { EnsureUVFlipbookStorage(); return m_UVOffsetScales; }
        const std::vector<glm::vec4>& GetUVOffsetScales() const { return m_UVOffsetScales; }

        std::vector<glm::vec4>& GetUVSubFrames() { EnsureUVFlipbookStorage(); return m_UVSubFrames; }
        const std::vector<glm::vec4>& GetUVSubFrames() const { return m_UVSubFrames; }

        std::vector<glm::vec4>& GetStartColors() { return m_StartColors; }
        const std::vector<glm::vec4>& GetStartColors() const { return m_StartColors; }

        std::vector<glm::vec4>& GetEndColors() { return m_EndColors; }
        const std::vector<glm::vec4>& GetEndColors() const { return m_EndColors; }

        std::vector<glm::vec4>& GetColorMultipliers() { EnsureColorMultiplierStorage(); return m_ColorMultipliers; }
        const std::vector<glm::vec4>& GetColorMultipliers() const { return m_ColorMultipliers; }

        std::vector<float>& GetStartSizes() { return m_StartSizes; }
        const std::vector<float>& GetStartSizes() const { return m_StartSizes; }

        std::vector<float>& GetEndSizes() { return m_EndSizes; }
        const std::vector<float>& GetEndSizes() const { return m_EndSizes; }

        std::vector<uint32_t>& GetCustomFlags() { return m_CustomFlags; }
        const std::vector<uint32_t>& GetCustomFlags() const { return m_CustomFlags; }

        std::vector<uint32_t>& GetParticleUIDs() { return m_ParticleUIDs; }
        const std::vector<uint32_t>& GetParticleUIDs() const { return m_ParticleUIDs; }

        std::vector<glm::vec4>& GetRandomFractions() { return m_RandomFractions; }
        const std::vector<glm::vec4>& GetRandomFractions() const { return m_RandomFractions; }

        std::vector<glm::vec4>& GetCustomData() { EnsureCustomDataStorage(); return m_CustomData; }
        const std::vector<glm::vec4>& GetCustomData() const { return m_CustomData; }

        std::vector<glm::vec3>& GetScale3D() { Ensure3DTransformStorage(); return m_Scale3D; }
        const std::vector<glm::vec3>& GetScale3D() const { return m_Scale3D; }

        std::vector<glm::quat>& GetOrientations3D() { Ensure3DTransformStorage(); return m_Orientations3D; }
        const std::vector<glm::quat>& GetOrientations3D() const { return m_Orientations3D; }

        std::vector<glm::vec3>& GetAngularVelocities3D() { Ensure3DTransformStorage(); return m_AngularVelocities3D; }
        const std::vector<glm::vec3>& GetAngularVelocities3D() const { return m_AngularVelocities3D; }

        std::vector<uint8_t>& GetHas3DTransforms() { Ensure3DTransformStorage(); return m_Has3DTransforms; }
        const std::vector<uint8_t>& GetHas3DTransforms() const { return m_Has3DTransforms; }

        uint32_t GetNextParticleUID() const { return m_NextParticleUID; }

    private:
        void SyncMemoryTelemetry();

        uint32_t m_Capacity = 0;
        uint32_t m_ActiveCount = 0;
        uint32_t m_NextParticleUID = 1;
        uint64_t m_TrackedMemoryBytes = 0;
        bool m_HasUVFlipbookStorage = false;
        bool m_HasColorMultiplierStorage = false;
        bool m_HasCustomDataStorage = false;
        bool m_Has3DTransformStorage = false;

        // Core 2D SoA contiguous vectors (136 B/particle) eagerly allocated to m_Capacity
        std::vector<glm::vec3> m_Positions;
        std::vector<glm::vec3> m_Velocities;
        std::vector<glm::vec3> m_Accelerations;
        std::vector<glm::vec4> m_Colors;
        std::vector<float> m_Sizes;
        std::vector<float> m_Rotations;
        std::vector<float> m_AngularVelocities;
        std::vector<float> m_Ages;
        std::vector<float> m_Lifetimes;
        std::vector<glm::vec4> m_StartColors;
        std::vector<glm::vec4> m_EndColors;
        std::vector<float> m_StartSizes;
        std::vector<float> m_EndSizes;
        std::vector<uint32_t> m_CustomFlags;
        std::vector<uint32_t> m_ParticleUIDs;
        std::vector<glm::vec4> m_RandomFractions;

        // Optional auxiliary SoA blocks (105 B/particle combined) allocated lazily on demand
        std::vector<glm::vec4> m_UVOffsetScales;
        std::vector<glm::vec4> m_UVSubFrames;
        std::vector<glm::vec4> m_ColorMultipliers;
        std::vector<glm::vec4> m_CustomData;
        std::vector<glm::vec3> m_Scale3D;
        std::vector<glm::quat> m_Orientations3D;
        std::vector<glm::vec3> m_AngularVelocities3D;
        std::vector<uint8_t> m_Has3DTransforms;
    };

}
