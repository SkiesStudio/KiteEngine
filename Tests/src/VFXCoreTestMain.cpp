#include <Axle/CurlNoise.hpp>
#include <Axle/ParticleCollision.hpp>
#include <Axle/ParticleEffectDefinition.hpp>
#include <Axle/ParticleEffectSerializer.hpp>
#include <Axle/ParticleEmitter.hpp>
#include <Axle/ParticleForceField.hpp>
#include <Axle/ParticleMeshSampler.hpp>
#include <Axle/ParticlePool.hpp>
#include <Axle/ParticleSystem.hpp>
#include <Axle/VFXEditorDocument.hpp>
#include <cmath>
#include <iostream>
#include <vector>

#define VFX_CORE_CHECK(cond, msg)                                                                  \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "AxleVFXCoreTests FAIL: " << (msg) << " (" << #cond << ")\n";             \
            return false;                                                                          \
        }                                                                                          \
    } while (false)

namespace {

    bool TestParticlePoolLifecycle() {
        Axle::ParticlePool pool(4);
        Axle::ParticleSpawnData s;
        s.Lifetime = 2.0f;
        s.StartSize = 1.0f;
        s.EndSize = 2.0f;

        for (uint32_t i = 0; i < 4; ++i) {
            s.Position = glm::vec3(static_cast<float>(i), 0.0f, 0.0f);
            VFX_CORE_CHECK(pool.Spawn(s) == i, "Spawn returns dense index");
        }
        VFX_CORE_CHECK(pool.IsFull(), "Pool reports full at capacity");
        VFX_CORE_CHECK(pool.Spawn(s) == Axle::ParticlePool::INVALID_INDEX, "Overflow spawn returns INVALID_INDEX");

        pool.Kill(1);
        VFX_CORE_CHECK(pool.GetActiveCount() == 3, "Kill decrements active count");
        VFX_CORE_CHECK(pool.GetPositions()[1].x == 3.0f, "Kill swap-deletes last active particle into slot 1");

        pool.Reset();
        VFX_CORE_CHECK(pool.IsEmpty(), "Reset clears active particles");
        return true;
    }

    bool TestParticleSystemDeterminismAndSpace() {
        Axle::ParticleEmitterConfig cfg = Axle::ParticleEmitterConfig::CreateNeutral();
        cfg.EmissionRate = 30.0f;
        cfg.Lifetime = {1.5f, 2.5f};
        cfg.InitialSpeed = {1.0f, 3.0f};
        cfg.SimulationSpace = Axle::ParticleSimulationSpace::World;

        Axle::ParticleSystem sysA(cfg);
        Axle::ParticleSystem sysB(cfg);
        sysA.SetSeed(424242u);
        sysB.SetSeed(424242u);

        const glm::vec3 origin(2.0f, 1.0f, -3.0f);
        const glm::quat ident(1.0f, 0.0f, 0.0f, 0.0f);
        for (int tick = 0; tick < 30; ++tick) {
            sysA.Update(1.0f / 60.0f, origin, ident);
            sysB.Update(1.0f / 60.0f, origin, ident);
        }
        sysA.EmitBurst(5, origin, ident);
        sysB.EmitBurst(5, origin, ident);

        VFX_CORE_CHECK(sysA.GetActiveParticleCount() == sysB.GetActiveParticleCount() && sysA.GetActiveParticleCount() > 0,
                       "Seeded ParticleSystems produce identical active count");
        const uint32_t count = sysA.GetActiveParticleCount();
        for (uint32_t i = 0; i < count; ++i) {
            VFX_CORE_CHECK(sysA.GetPool().GetPositions()[i] == sysB.GetPool().GetPositions()[i],
                           "Seeded ParticleSystems produce bit-identical positions");
        }
        return true;
    }

    bool TestDefinitionAndSerializerRoundTrip() {
        Axle::ParticleEffectDefinition def = Axle::CreateDefaultParticleEffect("PureCpuCoreEffect");
        std::vector<std::string> errors;
        VFX_CORE_CHECK(Axle::ValidateParticleEffectDefinition(def, errors), "Default effect definition validates");
        VFX_CORE_CHECK(Axle::ValidateSubEmitterGraph(def, errors), "Default sub-emitter graph validates");

        const std::string text = Axle::ParticleEffectSerializer::Serialize(def);
        VFX_CORE_CHECK(!text.empty(), "Serialized effect text is non-empty");

        Axle::ParticleEffectDefinition loaded;
        std::vector<Axle::VFXDiagnostic> diags;
        VFX_CORE_CHECK(Axle::ParticleEffectSerializer::Deserialize(text, loaded, &diags),
                       "Effect deserializes cleanly");
        VFX_CORE_CHECK(loaded == def, "Serialized and deserialized definitions match");
        return true;
    }

    bool TestCollisionForceCurlAndMeshSampler() {
        Axle::ParticleCollisionPlane plane(glm::vec3(0.0f, 1.0f, 0.0f), 0.0f, 0.5f, 0.0f, false);
        glm::vec3 pos(0.0f, 0.02f, 0.0f);
        glm::vec3 vel(0.0f, -4.0f, 0.0f);
        VFX_CORE_CHECK(Axle::ParticleCollisionSolver::ResolvePlane(plane, pos, vel, 0.05f, 0.5f, 0.0f, 0.1f),
                       "Plane collision resolves penetration");
        VFX_CORE_CHECK(pos.y >= 0.05f - 1e-4f && vel.y > 0.0f, "Plane collision bounces velocity upward");

        const auto attractor = Axle::ParticleForceField::CreateAttractor(glm::vec3(0.0f), 10.0f, 20.0f);
        const glm::vec3 accel = attractor.Evaluate(glm::vec3(5.0f, 0.0f, 0.0f), glm::vec3(0.0f), 0.0f);
        VFX_CORE_CHECK(accel.x < 0.0f, "Attractor pulls particle toward origin");

        const float div = Axle::CurlNoise::ComputeDivergence(glm::vec3(1.25f, -0.75f, 2.5f), 1.0f, 1.0f, 2);
        VFX_CORE_CHECK(std::isfinite(div) && std::abs(div) < 1e-2f, "CurlNoise divergence stays near zero");

        Axle::ParticleMeshSampler sampler;
        const std::vector<glm::vec3> verts = {{0.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 2.0f}};
        const std::vector<uint32_t> indices = {0, 1, 2};
        VFX_CORE_CHECK(sampler.Build(verts, indices), "MeshSampler builds valid triangle CDF");
        std::mt19937 rng(99u);
        glm::vec3 sp{}, sn{};
        VFX_CORE_CHECK(sampler.Sample(sp, sn, rng), "MeshSampler samples triangle surface");
        VFX_CORE_CHECK(std::abs(glm::length(sn) - 1.0f) < 1e-3f && sp.x >= -1e-4f && sp.z >= -1e-4f,
                       "MeshSampler returns unit normal and in-triangle sample");
        return true;
    }

    bool TestVFXEditorDocumentTransactions() {
        Axle::VFXEditorDocument doc;
        doc.NewEffect("DocTx");
        VFX_CORE_CHECK(!doc.IsDirty(), "New document starts clean");
        const auto emitterId = doc.AddEmitter("SparkLayer");
        VFX_CORE_CHECK(!emitterId.empty() && doc.IsDirty() && doc.CanUndo(), "AddEmitter records undoable change");
        VFX_CORE_CHECK(doc.Undo(), "Undo succeeds");
        VFX_CORE_CHECK(!doc.IsDirty() && doc.CanRedo(), "Undo returns to clean state");
        VFX_CORE_CHECK(doc.Redo(), "Redo succeeds");
        VFX_CORE_CHECK(doc.IsDirty(), "Redo restores dirty state");
        doc.DiscardChanges();
        VFX_CORE_CHECK(!doc.IsDirty(), "DiscardChanges resets dirty flag");
        return true;
    }

} // namespace

int main() {
    if (!TestParticlePoolLifecycle()) return 1;
    if (!TestParticleSystemDeterminismAndSpace()) return 1;
    if (!TestDefinitionAndSerializerRoundTrip()) return 1;
    if (!TestCollisionForceCurlAndMeshSampler()) return 1;
    if (!TestVFXEditorDocumentTransactions()) return 1;
    std::cout << "AxleVFXCoreTests: all pure-CPU VFX foundation tests passed.\n";
    return 0;
}
