#pragma once
#include <Kite/Types.hpp>
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <array>

namespace Kite {

    enum class BroadPhaseCategory : u8 {
        NonMoving = 0,
        Moving = 1,
        StaticSensor = 2,
        Debris = 3
    };

    namespace Layers {
        static constexpr u32 NUM_GAME_LAYERS = 32;
        static constexpr JPH::ObjectLayer NON_MOVING = 0;
        static constexpr JPH::ObjectLayer MOVING = 32;
        static constexpr JPH::ObjectLayer STATIC_SENSOR = 64;
        static constexpr JPH::ObjectLayer DEBRIS = 96;
        static constexpr JPH::ObjectLayer NUM_LAYERS = 128;

        constexpr JPH::ObjectLayer Make(BroadPhaseCategory category, u8 gameLayer = 0) {
            return static_cast<JPH::ObjectLayer>((static_cast<u32>(category) << 5u) | (static_cast<u32>(gameLayer) & 31u));
        }

        constexpr JPH::ObjectLayer Make(bool isMoving, bool isSensor, bool isDebris, u8 gameLayer = 0) {
            if (!isMoving) {
                return Make(isSensor ? BroadPhaseCategory::StaticSensor : BroadPhaseCategory::NonMoving, gameLayer);
            }
            return Make((isDebris && !isSensor) ? BroadPhaseCategory::Debris : BroadPhaseCategory::Moving, gameLayer);
        }

        constexpr JPH::ObjectLayer Make(bool isMoving, u8 gameLayer = 0) {
            return Make(isMoving ? BroadPhaseCategory::Moving : BroadPhaseCategory::NonMoving, gameLayer);
        }

        constexpr BroadPhaseCategory GetBroadPhaseCategory(JPH::ObjectLayer layer) {
            return static_cast<BroadPhaseCategory>((layer >> 5u) & 3u);
        }

        constexpr bool IsMoving(JPH::ObjectLayer layer) {
            const BroadPhaseCategory cat = GetBroadPhaseCategory(layer);
            return cat == BroadPhaseCategory::Moving || cat == BroadPhaseCategory::Debris;
        }

        constexpr bool IsStaticSensor(JPH::ObjectLayer layer) {
            return GetBroadPhaseCategory(layer) == BroadPhaseCategory::StaticSensor;
        }

        constexpr bool IsDebris(JPH::ObjectLayer layer) {
            return GetBroadPhaseCategory(layer) == BroadPhaseCategory::Debris;
        }

        constexpr u8 GetGameLayer(JPH::ObjectLayer layer) {
            return static_cast<u8>(layer & 31u);
        }
    }

    namespace BroadPhaseLayers {
        static constexpr JPH::BroadPhaseLayer NON_MOVING(0);
        static constexpr JPH::BroadPhaseLayer MOVING(1);
        static constexpr JPH::BroadPhaseLayer STATIC_SENSOR(2);
        static constexpr JPH::BroadPhaseLayer DEBRIS(3);
        static constexpr JPH::uint NUM_LAYERS = 4;
    }

    /**
     * @brief Symmetric 32x32 game-layer collision matrix backed by bitmasks.
     */
    struct LayerCollisionMatrix {
        std::array<u32, Layers::NUM_GAME_LAYERS> Rows{};

        LayerCollisionMatrix() { Reset(); }

        void Reset() { Rows.fill(0xFFFFFFFFu); }

        bool GetCanCollide(u8 layerA, u8 layerB) const {
            if (layerA >= Layers::NUM_GAME_LAYERS || layerB >= Layers::NUM_GAME_LAYERS) return false;
            return (Rows[layerA] & (1u << layerB)) != 0u;
        }

        void SetCanCollide(u8 layerA, u8 layerB, bool canCollide) {
            if (layerA >= Layers::NUM_GAME_LAYERS || layerB >= Layers::NUM_GAME_LAYERS) return;
            const u32 bitB = (1u << layerB);
            const u32 bitA = (1u << layerA);
            if (canCollide) {
                Rows[layerA] |= bitB;
                Rows[layerB] |= bitA;
            } else {
                Rows[layerA] &= ~bitB;
                Rows[layerB] &= ~bitA;
            }
        }
    };

    // Class that determines if an object layer can collide with another object layer
    class ObjectLayerPairFilterImpl : public JPH::ObjectLayerPairFilter {
    public:
        explicit ObjectLayerPairFilterImpl(const LayerCollisionMatrix* matrix = nullptr)
            : m_Matrix(matrix) {}

        void SetMatrix(const LayerCollisionMatrix* matrix) { m_Matrix = matrix; }

        virtual bool ShouldCollide(JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override {
            if (inObject1 >= Layers::NUM_LAYERS || inObject2 >= Layers::NUM_LAYERS) {
                JPH_ASSERT(false);
                return false;
            }
            const BroadPhaseCategory cat1 = Layers::GetBroadPhaseCategory(inObject1);
            const BroadPhaseCategory cat2 = Layers::GetBroadPhaseCategory(inObject2);
            const bool isStatic1 = (cat1 == BroadPhaseCategory::NonMoving || cat1 == BroadPhaseCategory::StaticSensor);
            const bool isStatic2 = (cat2 == BroadPhaseCategory::NonMoving || cat2 == BroadPhaseCategory::StaticSensor);
            if (isStatic1 && isStatic2) {
                return false;
            }
            if ((cat1 == BroadPhaseCategory::StaticSensor && cat2 == BroadPhaseCategory::Debris) ||
                (cat2 == BroadPhaseCategory::StaticSensor && cat1 == BroadPhaseCategory::Debris)) {
                return false;
            }
            if (cat1 == BroadPhaseCategory::Debris && cat2 == BroadPhaseCategory::Debris) {
                return false;
            }
            if (!m_Matrix) return true;
            return m_Matrix->GetCanCollide(Layers::GetGameLayer(inObject1), Layers::GetGameLayer(inObject2));
        }

    private:
        const LayerCollisionMatrix* m_Matrix = nullptr;
    };

    // Class that maps an ObjectLayer to a BroadPhaseLayer
    class BPLayerInterfaceImpl : public JPH::BroadPhaseLayerInterface {
    public:
        BPLayerInterfaceImpl() {
            for (JPH::ObjectLayer i = 0; i < Layers::NUM_LAYERS; ++i) {
                switch (Layers::GetBroadPhaseCategory(i)) {
                    case BroadPhaseCategory::NonMoving:    mObjectToBroadPhase[i] = BroadPhaseLayers::NON_MOVING; break;
                    case BroadPhaseCategory::Moving:       mObjectToBroadPhase[i] = BroadPhaseLayers::MOVING; break;
                    case BroadPhaseCategory::StaticSensor: mObjectToBroadPhase[i] = BroadPhaseLayers::STATIC_SENSOR; break;
                    case BroadPhaseCategory::Debris:       mObjectToBroadPhase[i] = BroadPhaseLayers::DEBRIS; break;
                }
            }
        }

        virtual JPH::uint GetNumBroadPhaseLayers() const override {
            return BroadPhaseLayers::NUM_LAYERS;
        }

        virtual JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer inLayer) const override {
            JPH_ASSERT(inLayer < Layers::NUM_LAYERS);
            return mObjectToBroadPhase[inLayer];
        }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
        virtual const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer inLayer) const override {
            switch ((JPH::BroadPhaseLayer::Type)inLayer) {
                case (JPH::BroadPhaseLayer::Type)BroadPhaseLayers::NON_MOVING:    return "NON_MOVING";
                case (JPH::BroadPhaseLayer::Type)BroadPhaseLayers::MOVING:        return "MOVING";
                case (JPH::BroadPhaseLayer::Type)BroadPhaseLayers::STATIC_SENSOR: return "STATIC_SENSOR";
                case (JPH::BroadPhaseLayer::Type)BroadPhaseLayers::DEBRIS:        return "DEBRIS";
                default: JPH_ASSERT(false); return "INVALID";
            }
        }
#endif

    private:
        JPH::BroadPhaseLayer mObjectToBroadPhase[Layers::NUM_LAYERS];
    };

    // Class that determines if an object layer can collide with a broadphase layer
    class ObjectVsBroadPhaseLayerFilterImpl : public JPH::ObjectVsBroadPhaseLayerFilter {
    public:
        virtual bool ShouldCollide(JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override {
            if (inLayer1 >= Layers::NUM_LAYERS) {
                JPH_ASSERT(false);
                return false;
            }
            switch (Layers::GetBroadPhaseCategory(inLayer1)) {
                case BroadPhaseCategory::NonMoving:
                    return inLayer2 == BroadPhaseLayers::MOVING || inLayer2 == BroadPhaseLayers::DEBRIS;
                case BroadPhaseCategory::Moving:
                    return true;
                case BroadPhaseCategory::StaticSensor:
                    return inLayer2 == BroadPhaseLayers::MOVING;
                case BroadPhaseCategory::Debris:
                    return inLayer2 == BroadPhaseLayers::NON_MOVING || inLayer2 == BroadPhaseLayers::MOVING;
                default:
                    return false;
            }
        }
    };

}
