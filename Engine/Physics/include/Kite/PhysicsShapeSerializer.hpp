#pragma once
#include <Kite/Export.hpp>

#include <Kite/CryptoHash.hpp>
#include <Kite/PhysicsShapeCache.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/Types.hpp>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    inline constexpr char kPhysicsCookedDomain[4] = { 'P', 'H', 'Y', 'S' };
    inline constexpr char kPhysicsMetaSection[4] = { 'M', 'E', 'T', 'A' };
    inline constexpr char kPhysicsShapeSection[4] = { 'S', 'H', 'A', 'P' };
    inline constexpr uint32_t kPhysicsCookedMetaSchemaVersion = 1;
    inline constexpr uint32_t kPhysicsCookedShapeSchemaVersion = 1;

    struct CookedPhysicsShapeMetaV1 {
        uint32_t MagicVersion = 1;
        uint32_t JoltVersion = 0;
        uint32_t JoltFeatures = 0;
        uint32_t ShapeKind = 0; // static_cast<uint32_t>(PhysicsShapeKind)
        uint32_t TriangleOrVertexCount = 0;
        float BoundsMin[3]{ 0.0f, 0.0f, 0.0f };
        float BoundsMax[3]{ 0.0f, 0.0f, 0.0f };
        uint32_t MaterialSlotCount = 0;
        uint32_t BinaryStreamMode = 1; // 1 = SaveWithChildren, 0 = SaveBinaryState
    };
    static_assert(sizeof(CookedPhysicsShapeMetaV1) == 52, "CookedPhysicsShapeMetaV1 must be tightly packed 52 bytes");

    /**
     * @brief Deterministic Jolt physics shape construction and KTDC PHYS binary serializer/deserializer.
     */
    class PhysicsShapeSerializer {
    public:
        KITE_API static uint32_t GetExpectedJoltVersion();
        KITE_API static uint32_t GetExpectedJoltFeatures();

        KITE_API static JPH::ShapeSettings::ShapeResult BuildConvexHullResult(std::span<const glm::vec3> vertices,
                                                                     f32 maxConvexRadius,
                                                                     f32 hullTolerance,
                                                                     f32 density,
                                                                     const JPH::PhysicsMaterial* material);

        KITE_API static JPH::ShapeSettings::ShapeResult BuildMeshResult(std::span<const glm::vec3> vertices,
                                                               std::span<const u32> indices,
                                                               const JPH::PhysicsMaterial* material,
                                                               uint32_t* outValidTriangleCount = nullptr,
                                                               std::span<const u32> perTriangleSurfaceTagIds = {},
                                                               uint32_t* outMaterialSlotCount = nullptr);

        KITE_API static bool CookShapeToKTDC(const ShapeDesc& shapeDesc,
                                    std::span<const glm::vec3> vertices,
                                    std::span<const u32> indices,
                                    const SHA256Digest& productKey,
                                    std::vector<uint8_t>& outBytes,
                                    CookedPhysicsShapeMetaV1* outMeta = nullptr,
                                    std::string* outError = nullptr,
                                    std::span<const u32> perTriangleSurfaceTagIds = {});

        KITE_API static JPH::ShapeRefC DeserializeShapeFromKTDC(std::span<const uint8_t> bytes,
                                                       CookedPhysicsShapeMetaV1* outMeta = nullptr,
                                                       std::string* outError = nullptr);
    };

} // namespace Kite
