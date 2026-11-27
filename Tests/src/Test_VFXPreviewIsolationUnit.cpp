#include "VFXTestHarness.hpp"
#include <Axle/ParticleSystem.hpp>
#include <Axle/VFXEditorPanel.hpp>
#include <Axle/Scene.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Components.hpp>
#include <Axle/VFXComponents.hpp>
#include <Axle/SceneVFXSystem.hpp>

namespace {
    bool TestBaselineSystemIsolation() {
        Axle::ParticleEmitterConfig cfg;
        cfg.MaxParticles = 100;
        cfg.EmissionRate = 50.0f;

        Axle::ParticleSystem systemA(cfg);
        Axle::ParticleSystem systemB(cfg);

        systemA.SetEmitting(true);
        systemA.Update(0.1f);

        VFX_TEST_CHECK(systemA.GetActiveParticleCount() > 0, "System A should have emitted particles");
        VFX_TEST_CHECK(systemB.GetActiveParticleCount() == 0, "System B must remain unaffected by System A");
        return true;
    }

    bool TestSelectionIdempotenceAndPreservation() {
        auto scene = std::make_shared<Axle::Scene>();
        auto entity = scene->CreateEntity("CampfireEffect");
        auto& vfx = entity.AddComponent<Axle::VFXComponent>();
        vfx.InlineDefinition.SchemaVersion = 3;
        vfx.InlineDefinition.Name = "CampfireEffect";
        vfx.InlineDefinition.Emitters.clear();

        Axle::EmitterDefinition flameEd;
        flameEd.Id = "flame";
        flameEd.Name = "Flame";
        flameEd.Config.Name = "Flame";
        flameEd.Config.MaxParticles = 128;
        flameEd.Config.EmissionRate = 30.0f;
        vfx.InlineDefinition.Emitters.push_back(flameEd);

        Axle::EmitterDefinition sparksEd;
        sparksEd.Id = "sparks";
        sparksEd.Name = "Sparks";
        sparksEd.Config.Name = "Sparks";
        sparksEd.Config.MaxParticles = 64;
        sparksEd.Config.EmissionRate = 15.0f;
        vfx.InlineDefinition.Emitters.push_back(sparksEd);

        Axle::VFXEditorPanel panel;
        panel.SetSceneContext(scene.get());
        panel.SetSelectedEntity(entity);

        VFX_TEST_CHECK(panel.GetEmitterStackCount() == 2, "Panel should have loaded 2 emitter stacks");
        VFX_TEST_CHECK(panel.GetSelectedStackIndex() == 0, "Initial stack index should be 0");

        // Select second stack and set scrubber time
        panel.SelectEmitterStack(1);
        panel.SetPlaybackScrubberTime(1.75f);
        VFX_TEST_CHECK(panel.GetSelectedStackIndex() == 1, "Selected stack index should be 1");
        VFX_TEST_APPROX_EQUAL(panel.GetPlaybackScrubberTime(), 1.75f, 0.001f, "Scrubber time should be 1.75");

        // Simulate subsequent frame selection calls in EditorLayer with the same entity
        panel.SetSelectedEntity(entity);
        panel.SetSelectedEntity(entity);

        // Verify selection and scrubber time were NOT reset
        VFX_TEST_CHECK(panel.GetSelectedStackIndex() == 1, "Selected stack index must remain 1 after repeated SetSelectedEntity");
        VFX_TEST_APPROX_EQUAL(panel.GetPlaybackScrubberTime(), 1.75f, 0.001f, "Scrubber time must be preserved after repeated SetSelectedEntity");
        VFX_TEST_CHECK(panel.GetEmitterStackCount() == 2, "Stack count must remain 2");

        // Test scene context detach
        panel.SetSceneContext(nullptr);
        VFX_TEST_CHECK(!panel.GetSelectedEntity(), "Selected entity should be detached when scene context cleared");
        VFX_TEST_CHECK(panel.GetEmitterStackCount() == 2, "Working stacks must be preserved even after scene detach");

        return true;
    }

    bool TestPreviewRuntimeIsolation() {
        // 1. VFXRuntimeEmitterStack copy/re-init independence
        Axle::ParticleEmitterConfig cfg;
        cfg.MaxParticles = 100;
        cfg.EmissionRate = 50.0f;
        Axle::VFXRuntimeEmitterStack stack1;
        stack1.Id = "test-stack";
        stack1.Name = "TestStack";
        stack1.Config = cfg;
        stack1.Initialize();
        Axle::VFXRuntimeEmitterStack stack2 = stack1;
        stack2.System.reset();
        stack2.Initialize();
        VFX_TEST_CHECK(stack1.System != nullptr, "Stack1 system must exist");
        VFX_TEST_CHECK(stack2.System != nullptr, "Stack2 system must exist");
        VFX_TEST_CHECK(stack1.System != stack2.System, "Re-initialized stack copy owns distinct ParticleSystem");

        // 2. Scene::Copy runtime isolation
        auto sceneA = std::make_shared<Axle::Scene>();
        auto entA = sceneA->CreateEntity("VFXEntityA");
        entA.AddComponent<Axle::VFXComponent>(cfg);
        const auto handleA = sceneA->GetVFXSystem().EnsureInstance(*sceneA, static_cast<entt::entity>(entA));

        auto sceneB = Axle::Scene::Copy(sceneA);
        auto viewB = sceneB->GetRegistry().view<Axle::VFXComponent>();
        VFX_TEST_CHECK(!viewB.empty(), "Copied scene preserves VFXComponent");
        const auto& compB = viewB.get<Axle::VFXComponent>(*viewB.begin());
        VFX_TEST_CHECK(!compB.RuntimeHandle.IsValid(), "Copied VFXComponent clears transient runtime handle");
        const auto handleB = sceneB->GetVFXSystem().EnsureInstance(*sceneB, *viewB.begin());
        const auto* instA = sceneA->GetVFXSystem().GetInstance(handleA);
        const auto* instB = sceneB->GetVFXSystem().GetInstance(handleB);
        VFX_TEST_CHECK(instA && instB && instA->Emitters[0].System != instB->Emitters[0].System,
                       "Copied scene owns distinct ParticleSystem pool");

        // 3. VFXEditorPanel preview system independence from scene entity
        auto scene = std::make_shared<Axle::Scene>();
        auto entity = scene->CreateEntity("VFXEntity");
        entity.AddComponent<Axle::VFXComponent>(cfg);
        const auto sceneHandle = scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(entity));
        const auto* sceneInst = scene->GetVFXSystem().GetInstance(sceneHandle);
        Axle::VFXEditorPanel panel;
        panel.SetSceneContext(scene.get());
        panel.SetSelectedEntity(entity);

        VFX_TEST_CHECK(panel.GetPreviewSystem() != nullptr, "Preview system must exist");
        VFX_TEST_CHECK(sceneInst != nullptr && panel.GetPreviewSystem() != sceneInst->Emitters[0].System.get(),
                       "Preview system must be independent from scene entity system");

        // 4. Updating preview does not advance or mutate scene entity system
        panel.GetPreviewSystem()->SetEmitting(true);
        panel.GetPreviewSystem()->Update(0.1f);
        VFX_TEST_CHECK(panel.GetPreviewSystem()->GetActiveParticleCount() > 0, "Preview system should have particles");
        VFX_TEST_CHECK(sceneInst->Emitters[0].System->GetActiveParticleCount() == 0, "Scene entity system must remain at 0 particles");

        return true;
    }

    bool TestStackEditPreservationOnApply() {
        auto scene = std::make_shared<Axle::Scene>();
        auto entity = scene->CreateEntity("CampfireVFX");
        auto& vfx = entity.AddComponent<Axle::VFXComponent>();
        vfx.InlineDefinition.SchemaVersion = 3;
        vfx.InlineDefinition.Name = "CampfireVFX";
        vfx.InlineDefinition.Emitters.clear();

        Axle::EmitterDefinition baseFlame;
        baseFlame.Id = "base-flame";
        baseFlame.Name = "BaseFlame";
        baseFlame.Config.Name = "BaseFlame";
        baseFlame.Config.EmissionRate = 25.0f;
        vfx.InlineDefinition.Emitters.push_back(baseFlame);

        Axle::EmitterDefinition smokePlume;
        smokePlume.Id = "smoke-plume";
        smokePlume.Name = "SmokePlume";
        smokePlume.Config.Name = "SmokePlume";
        smokePlume.Config.EmissionRate = 10.0f;
        vfx.InlineDefinition.Emitters.push_back(smokePlume);
        scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(entity));

        Axle::VFXEditorPanel panel;
        panel.SetSceneContext(scene.get());
        panel.SetSelectedEntity(entity);

        // Select the secondary stack (SmokePlume at index 1)
        panel.SelectEmitterStack(1);
        VFX_TEST_CHECK(panel.GetSelectedStackIndex() == 1, "Selected stack must be 1");
        VFX_TEST_CHECK(panel.GetConfig().Name == "SmokePlume", "Config should match selected stack");

        // Mutate the secondary stack's emission rate and apply cleanly through panel API
        panel.GetConfig().EmissionRate = 88.0f;
        VFX_TEST_CHECK(panel.ApplyToSelectedEntity(), "ApplyToSelectedEntity must succeed");

        // Verify: Primary stack (index 0) was preserved and NOT overwritten by index 1
        VFX_TEST_CHECK(vfx.InlineDefinition.Emitters.size() == 2, "Both emitters preserved on apply");
        VFX_TEST_CHECK(vfx.InlineDefinition.Emitters[0].Config.Name == "BaseFlame", "Primary stack name must remain BaseFlame");
        VFX_TEST_APPROX_EQUAL(vfx.InlineDefinition.Emitters[0].Config.EmissionRate, 25.0f, 0.001f, "Primary stack rate must remain 25.0");

        // Verify: Secondary stack received the modified rate
        VFX_TEST_CHECK(vfx.InlineDefinition.Emitters[1].Config.Name == "SmokePlume", "Secondary stack name must be SmokePlume");
        VFX_TEST_APPROX_EQUAL(vfx.InlineDefinition.Emitters[1].Config.EmissionRate, 88.0f, 0.001f, "Secondary stack rate must be 88.0");

        return true;
    }

    bool TestPlayPreservesAuthoredDisabledState() {
        auto scene = std::make_shared<Axle::Scene>();
        auto ent = scene->CreateEntity("DisabledChildTest");
        auto& vfx = ent.AddComponent<Axle::VFXComponent>();
        vfx.InlineDefinition.SchemaVersion = 3;
        vfx.InlineDefinition.Name = "DisabledChildTest";
        vfx.InlineDefinition.Emitters.clear();

        Axle::EmitterDefinition flame;
        flame.Id = "flame";
        flame.Name = "Flame";
        flame.Enabled = true;
        flame.Config.Name = "Flame";
        vfx.InlineDefinition.Emitters.push_back(flame);

        Axle::EmitterDefinition embers;
        embers.Id = "embers";
        embers.Name = "Embers";
        embers.Enabled = false; // Authored as disabled!
        embers.Config.Name = "Embers";
        vfx.InlineDefinition.Emitters.push_back(embers);

        const auto handle = scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(ent));
        auto* inst = scene->GetVFXSystem().GetInstance(handle);
        VFX_TEST_CHECK(inst != nullptr && inst->Emitters.size() == 2, "Runtime instance has 2 emitters");

        // 1. Calling Play() must NOT set embers.Enabled = true!
        scene->GetVFXSystem().Play(handle);
        VFX_TEST_CHECK(inst->Playing == true, "Instance should be playing");
        VFX_TEST_CHECK(inst->Emitters[0].Enabled == true, "Flame stack must remain enabled");
        VFX_TEST_CHECK(inst->Emitters[1].Enabled == false, "Embers stack must RETAIN authored disabled state after Play()");

        VFX_TEST_CHECK(inst->Emitters[0].System->IsEmitting() == true, "Enabled stack system must emit");
        VFX_TEST_CHECK(inst->Emitters[1].System->IsEmitting() == false, "Disabled stack system must NOT emit");

        // 2. Calling Stop() must NOT reset authored flame.Enabled to false
        scene->GetVFXSystem().Stop(handle);
        VFX_TEST_CHECK(inst->Playing == false, "Instance should stop playing");
        VFX_TEST_CHECK(inst->Emitters[0].Enabled == true, "Flame stack must retain enabled authored state after Stop()");
        VFX_TEST_CHECK(inst->Emitters[1].Enabled == false, "Embers stack must retain disabled authored state after Stop()");

        return true;
    }
}

static bool TestPanelDocumentIntegration() {
    Axle::VFXEditorPanel panel;
    VFX_TEST_CHECK(panel.GetEmitterStackCount() == 0 && panel.GetPreviewSystem() == nullptr, "Panel starts empty");
    panel.AddEmitterStack("First");
    auto first = panel.GetDocument().GetDefinition().Emitters[0].Id;
    auto firstConfig = panel.GetConfig();
    Axle::ParticleEmitterConfig second;
    second.Name = "Secondary";
    second.EmissionRate = 12;
    panel.AddEmitterStack("Secondary", second);
    VFX_TEST_CHECK(panel.GetDocument().IsDirty(), "Panel add marks document dirty");
    VFX_TEST_CHECK(panel.Undo() && panel.GetEmitterStackCount() == 1, "Panel undo removes added emitter");
    VFX_TEST_CHECK(panel.Redo() && panel.GetEmitterStackCount() == 2, "Panel redo restores added emitter");
    panel.RemoveEmitterStack(1);
    VFX_TEST_CHECK(panel.GetConfig().Name == firstConfig.Name,
                   "Delete selected emitter does not overwrite survivor");
    VFX_TEST_CHECK(panel.GetDocument().GetDefinition().Emitters[0].Id == first,
                   "Surviving ID remains stable");
    Axle::VFXTests::ScopedTempDir temp;
    auto path = (temp.Path / "panel.axleasset").string();
    VFX_TEST_CHECK(panel.SaveDocumentAs(path), "Panel save");
    VFX_TEST_CHECK(!panel.GetDocument().IsDirty(), "Save marks document clean");
    auto before = panel.GetDocument().GetDefinition();
    panel.GetConfig().Drag += 0.33f;
    panel.SelectEmitterStack(0);
    VFX_TEST_CHECK(panel.GetDocument().IsDirty(), "Module edit is dirty");
    VFX_TEST_CHECK(panel.Undo() && panel.GetDocument().GetDefinition() == before,
                   "Panel undo restores module values");
    VFX_TEST_CHECK(panel.SaveDocument() && panel.OpenDocument(path), "Panel save/reopen");
    VFX_TEST_CHECK(panel.GetDocument().GetDefinition() == before,
                   "Panel open/save round trip preserves identity");
    auto scene = std::make_shared<Axle::Scene>();
    auto sceneEntity = scene->CreateEntity("Other effect");
    sceneEntity.AddComponent<Axle::VFXComponent>();
    panel.SetSceneContext(scene.get());
    panel.SetSelectedEntity(sceneEntity);
    VFX_TEST_CHECK(panel.GetDocument().GetDefinition() == before,
                   "Scene polling cannot replace an opened asset document");
    scene.reset();
    panel.SetSceneContext(nullptr);
    VFX_TEST_CHECK(!panel.GetSelectedEntity(), "Scene detach does not dereference a destroyed registry");
    return true;
}

static bool TestPausedSeekAndLoopBoundary() {
    Axle::VFXEditorPanel direct, seek;
    direct.AddEmitterStack("Fixture");
    auto cfg = direct.GetConfig();
    cfg.Duration = 1.0f;
    cfg.Looping = true;
    direct.SetEmitterConfig(cfg);
    seek.GetDocument().LoadDefinition(direct.GetDocument().GetDefinition());
    seek.SyncStacksFromDocument();
    direct.PausePreview();
    seek.PausePreview();
    for (int i = 0; i < 60; ++i)
        direct.Step();
    seek.SeekTo(1.0f);
    VFX_TEST_APPROX_EQUAL(seek.GetPlaybackScrubberTime(), 1.0f, 0.0001f,
                          "Seek finishes exactly at looping duration");
    VFX_TEST_CHECK(direct.GetPreviewSystem()->GetPool().GetActiveCount() ==
                       seek.GetPreviewSystem()->GetPool().GetActiveCount(),
                   "Paused seek emits exactly as stepped simulation");
    const auto &a = direct.GetPreviewSystem()->GetPool();
    const auto &b = seek.GetPreviewSystem()->GetPool();
    for (uint32_t i = 0; i < a.GetActiveCount(); ++i)
        VFX_TEST_CHECK(a.GetPositions()[i] == b.GetPositions()[i], "Seek preserves deterministic positions");
    return true;
}

static bool TestSceneAndPanelSeekParityAndCallbackSuppression() {
    Axle::ParticleEffectDefinition def = Axle::CreateDefaultParticleEffect("SeekParity");
    def.Seed = 77u;
    def.Emitters[0].Name = "Main";
    def.Emitters[0].Config.Modules.SubEmitters = true;
    def.Emitters[0].Config.EmissionRate = 30.0f;
    def.Emitters[0].Config.Duration = 10.0f;
    def.Emitters[0].Config.Looping = true;
    def.Emitters[0].Config.PrewarmTime = 0.25f;
    def.Emitters[0].Config.SubEmitters.push_back(
        {Axle::SubEmitterTrigger::Birth, "Child", 1, 1.0f, true, false, 0.5f});

    Axle::EmitterDefinition childDef;
    childDef.Id = "Child";
    childDef.Name = "Child";
    childDef.TriggerOnly = true;
    childDef.Config = Axle::ParticleEmitterConfig::CreateNeutral();
    childDef.Config.Name = "Child";
    childDef.Config.EmissionRate = 0.0f;
    def.Emitters.push_back(childDef);

    // 1. VFXEditorPanel Seek
    Axle::VFXEditorPanel panel;
    panel.GetDocument().LoadDefinition(def);
    panel.SyncStacksFromDocument();
    panel.PausePreview();
    panel.ResetPreview();
    uint32_t panelCallbacks = 0;
    panel.GetPreviewSystem()->SetSubEmitterCallback(
        [&](Axle::SubEmitterTrigger, const std::string&, const glm::vec3&, const glm::vec3&, const glm::vec4&,
            uint32_t) { ++panelCallbacks; });
    panel.SeekTo(1.0f);

    // 2. SceneVFXSystem Seek parity
    auto scene = std::make_shared<Axle::Scene>();
    auto entity = scene->CreateEntity("ParityFX");
    auto& comp = entity.AddComponent<Axle::VFXComponent>();
    comp.InlineDefinition = def;
    comp.SeedOverride = 77u;
    auto handle = scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(entity));
    auto* inst = scene->GetVFXSystem().GetInstance(handle);
    VFX_TEST_CHECK(inst != nullptr, "SceneVFXSystem allocated SeekParity instance");
    uint32_t sceneCallbacks = 0;
    inst->Emitters[0].System->SetSubEmitterCallback(
        [&](Axle::SubEmitterTrigger, const std::string&, const glm::vec3&, const glm::vec3&, const glm::vec4&,
            uint32_t) { ++sceneCallbacks; });
    scene->GetVFXSystem().Seek(handle, 1.0f);

    VFX_TEST_CHECK(panelCallbacks == 0 && sceneCallbacks == 0,
                   "Both VFXEditorPanel and SceneVFXSystem suppress external callbacks during Seek");
    VFX_TEST_CHECK(scene->GetVFXSystem().GetSimulationTick(handle) == 60,
                   "SceneVFXSystem advances deterministically to tick 60 on Seek(1.0f)");

    const auto& pPool = panel.GetPreviewSystem()->GetPool();
    const auto& sPool = inst->Emitters[0].System->GetPool();
    VFX_TEST_CHECK(pPool.GetActiveCount() > 0 && pPool.GetActiveCount() == sPool.GetActiveCount(),
                   "Panel and Scene active particle counts match after Seek(1.0f)");
    for (uint32_t i = 0; i < pPool.GetActiveCount(); ++i) {
        VFX_TEST_CHECK(pPool.GetParticleUIDs()[i] == sPool.GetParticleUIDs()[i] &&
                           pPool.GetPositions()[i] == sPool.GetPositions()[i],
                       "Panel and Scene Seek(1.0f) produce bit-identical UIDs and positions");
    }

    // Bounded long Seek (> 300 immediate ticks) on SceneVFXSystem
    scene->GetVFXSystem().Seek(handle, 7.0f); // 420 ticks from tick 60 -> yields at 60 + 300 = 360
    VFX_TEST_CHECK(scene->GetVFXSystem().IsSeekPending(handle) &&
                       scene->GetVFXSystem().GetSimulationTick(handle) == 360,
                   "Long Seek yields after MaxImmediateSeekTicks (300) budget cleanly");
    scene->GetVFXSystem().PumpSeek(handle);
    VFX_TEST_CHECK(!scene->GetVFXSystem().IsSeekPending(handle) &&
                       scene->GetVFXSystem().GetSimulationTick(handle) == 420 && sceneCallbacks == 0,
                   "PumpSeek finishes remaining backlog deterministically");

    // Draining / Pause / Restart state checks
    scene->GetVFXSystem().StopEmitting(handle);
    VFX_TEST_CHECK(scene->GetVFXSystem().GetPlaybackState(handle) == Axle::VFXPlaybackState::Draining &&
                       !inst->Emitters[0].System->IsEmitting(),
                   "SceneVFXSystem StopEmitting enters Draining state");
    scene->GetVFXSystem().StopAndClear(handle);
    VFX_TEST_CHECK(scene->GetVFXSystem().GetPlaybackState(handle) == Axle::VFXPlaybackState::Stopped &&
                       scene->GetVFXSystem().GetActiveParticleCount(handle) == 0,
                   "SceneVFXSystem StopAndClear clears all particles");
    return true;
}

bool RunVFXPreviewIsolationUnitTests() {
    VFX_TEST_CHECK(TestPausedSeekAndLoopBoundary(), "Transport regression");
    VFX_TEST_CHECK(TestSceneAndPanelSeekParityAndCallbackSuppression(), "Scene vs Panel seek parity regression");
    VFX_TEST_CHECK(TestPanelDocumentIntegration(), "Panel document regression failed");
    std::cout << "  - Running TestBaselineSystemIsolation ...\n";
    VFX_TEST_CHECK(TestBaselineSystemIsolation(), "TestBaselineSystemIsolation failed");
    std::cout << "  - Running TestSelectionIdempotenceAndPreservation ...\n";
    VFX_TEST_CHECK(TestSelectionIdempotenceAndPreservation(), "TestSelectionIdempotenceAndPreservation failed");
    std::cout << "  - Running TestPreviewRuntimeIsolation ...\n";
    VFX_TEST_CHECK(TestPreviewRuntimeIsolation(), "TestPreviewRuntimeIsolation failed");
    std::cout << "  - Running TestStackEditPreservationOnApply ...\n";
    VFX_TEST_CHECK(TestStackEditPreservationOnApply(), "TestStackEditPreservationOnApply failed");
    std::cout << "  - Running TestPlayPreservesAuthoredDisabledState ...\n";
    VFX_TEST_CHECK(TestPlayPreservesAuthoredDisabledState(), "TestPlayPreservesAuthoredDisabledState failed");
    return true;
}
