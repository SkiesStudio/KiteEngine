#pragma once
#include <Kite/Types.hpp>
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <array>

namespace Kite {

    namespace Layers {
        static constexpr u32 NUM_GAME_LAYERS = 32;
        static constexpr JPH::ObjectLayer NON_MOVING = 0;
        static constexpr JPH::ObjectLayer MOVING = 32;
        static constexpr JPH::ObjectLayer NUM_LAYERS = 64;

        constexpr JPH::ObjectLayer Make(bool isMoving, u8 gameLayer = 0) {
            return static_cast<JPH::ObjectLayer>((isMoving ? 32u : 0u) | (static_cast<u32>(gameLayer) & 31u));
        }

        constexpr bool IsMoving(JPH::ObjectLayer layer) {
            return (layer & 32u) != 0;
        }

        constexpr u8 GetGameLayer(JPH::ObjectLayer layer) {
            return static_cast<u8>(layer & 31u);
        }
    }

    namespace BroadPhaseLayers {
        static constexpr JPH::BroadPhaseLayer NON_MOVING(0);
        static constexpr JPH::BroadPhaseLayer MOVING(1);
        static constexpr JPH::uint NUM_LAYERS = 2;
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
            if (!Layers::IsMoving(inObject1) && !Layers::IsMoving(inObject2)) {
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
                mObjectToBroadPhase[i] = Layers::IsMoving(i) ? BroadPhaseLayers::MOVING : BroadPhaseLayers::NON_MOVING;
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
                case (JPH::BroadPhaseLayer::Type)BroadPhaseLayers::NON_MOVING: return "NON_MOVING";
                case (JPH::BroadPhaseLayer::Type)BroadPhaseLayers::MOVING:     return "MOVING";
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
            if (!Layers::IsMoving(inLayer1)) {
                return inLayer2 == BroadPhaseLayers::MOVING;
            }
            return true;
        }
    };

}
