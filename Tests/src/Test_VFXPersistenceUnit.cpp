#include "VFXTestHarness.hpp"
#include "ScopedAssetTestRoot.hpp"
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/ParticleEffectSerializer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/AssetManager.hpp>
#include <Kite/Package.hpp>
#include <Kite/VFXResourceCache.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/ContentBrowserPanel.hpp>
#include <fstream>
#include <Kite/FileSystem.hpp>

namespace {
    bool TestContentBrowserCreatesVFXAsset() {
        Kite::VFXTests::ScopedTempDir tempDir("kite_create_vfx");
        auto first = Kite::ContentBrowserPanel::CreateNewVFXAsset(tempDir.Path);
        VFX_TEST_CHECK(!first.empty() && std::filesystem::is_regular_file(first), "Create menu writes a VFX asset");
        Kite::ParticleEffectDefinition loaded;
        VFX_TEST_CHECK(Kite::ParticleEffectSerializer::DeserializeFromFile(first.string(), loaded), "Created asset loads through production codec");
        uint64_t firstID=0, savedID=0;
        VFX_TEST_CHECK(Kite::FileSystem::ReadFileIdentity(first,firstID) && firstID!=0, "Native VFX embeds identity");
        VFX_TEST_CHECK(Kite::ParticleEffectSerializer::SerializeToFile(first.string(),loaded), "Resave native VFX");
        VFX_TEST_CHECK(Kite::FileSystem::ReadFileIdentity(first,savedID) && savedID==firstID, "VFX resave preserves identity");
        VFX_TEST_CHECK(loaded.Emitters.empty(), "Create writes an empty effect without a baked-in effect");
        Kite::VFXComponent component;
        component.SetReference(firstID, first.string());
        auto emptyCheckScene = std::make_shared<Kite::Scene>();
        auto emptyCheckEnt = emptyCheckScene->CreateEntity("EmptyCheck");
        emptyCheckEnt.AddComponent<Kite::VFXComponent>(component);
        const auto emptyHandle = emptyCheckScene->GetVFXSystem().EnsureInstance(*emptyCheckScene, static_cast<entt::entity>(emptyCheckEnt));
        const auto* emptyInst = emptyCheckScene->GetVFXSystem().GetInstance(emptyHandle);
        VFX_TEST_CHECK(emptyInst && emptyInst->Emitters.empty(), "Empty asset does not synthesize a runtime emitter");
        auto copied = component;
        VFX_TEST_CHECK(copied.InlineDefinition.Emitters.empty(), "Copy preserves empty effects");
        auto scene = std::make_shared<Kite::Scene>();
        auto entity = scene->CreateEntity("Empty effect");
        entity.AddComponent<Kite::VFXComponent>().SetInlineDefinition(loaded);
        auto scenePath = tempDir.Path / "empty.kitescene";
        Kite::SceneSerializer writer(scene.get());
        VFX_TEST_CHECK(writer.Serialize(scenePath), "Empty effect scene saves");
        auto restored = std::make_shared<Kite::Scene>();
        Kite::SceneSerializer reader(restored.get());
        VFX_TEST_CHECK(reader.Deserialize(scenePath), "Empty effect scene loads");
        auto view = restored->GetRegistry().view<Kite::VFXComponent>();
        VFX_TEST_CHECK(!view.empty() && view.get<Kite::VFXComponent>(*view.begin()).InlineDefinition.Emitters.empty(), "Scene round trip stays empty");
        auto second = Kite::ContentBrowserPanel::CreateNewVFXAsset(tempDir.Path);
        VFX_TEST_CHECK(!second.empty() && second != first, "Repeated Create preserves the existing asset");
        auto blocker = tempDir.Path / "not-a-directory";
        { std::ofstream file(blocker); file << "preserve"; }
        VFX_TEST_CHECK(Kite::ContentBrowserPanel::CreateNewVFXAsset(blocker).empty(), "Failed Create returns no selectable asset");
        std::vector<Kite::VFXDiagnostic> diagnostics;
        VFX_TEST_CHECK(!Kite::ParticleEffectSerializer::SerializeToFile((blocker / "blocked.kiteasset").string(), loaded, &diagnostics) &&
                       !diagnostics.empty(), "Invalid asset directory reports failure without requiring C++ exceptions");
        VFX_TEST_CHECK(std::filesystem::file_size(blocker) == 8, "Failed Create preserves the destination file");
        return true;
    }

    bool TestBaselineEmitterSerializer() {
        Kite::ParticleEffectDefinition effect;
        effect.SchemaVersion = 3;
        effect.Name = "BaselineV3";
        Kite::EmitterDefinition emitter;
        emitter.Id = "test_emitter";
        emitter.Name = "TestEmitter";
        emitter.Config.Name = "TestEmitter";
        emitter.Config.MaxParticles = 500;
        emitter.Config.EmissionRate = 25.0f;
        effect.Emitters.push_back(emitter);

        Kite::VFXTests::ScopedTempDir tempDir;
        auto path = tempDir.Path / "test_v3.kiteasset";
        VFX_TEST_CHECK(Kite::VFXAssetCodec::SaveToFile(path.string(), effect), "VFXAssetCodec v3 save");

        Kite::ParticleEffectDefinition loaded;
        VFX_TEST_CHECK(Kite::VFXAssetCodec::LoadFromFile(path.string(), loaded), "VFXAssetCodec v3 load");
        VFX_TEST_CHECK(loaded.SchemaVersion == 3, "SchemaVersion is 3");
        VFX_TEST_CHECK(loaded.Emitters.size() == 1, "Single emitter loaded");
        VFX_TEST_CHECK(loaded.Emitters[0].Config.Name == "TestEmitter", "Name preserved");
        VFX_TEST_CHECK(loaded.Emitters[0].Config.MaxParticles == 500, "MaxParticles preserved");
        VFX_TEST_APPROX_EQUAL(loaded.Emitters[0].Config.EmissionRate, 25.0f, 0.001f, "EmissionRate preserved");
        return true;
    }

    bool TestVFXEffectRoundTrip() {
        Kite::ParticleEffectDefinition effect;
        effect.SchemaVersion = 3;
        effect.Name = "CampfireEffect";
        effect.Seed = 1337;

        // Emitter 1: Flame
        Kite::EmitterDefinition flame;
        flame.Id = "flame-0001";
        flame.Name = "Flame";
        flame.Enabled = true;
        flame.TriggerOnly = false;
        flame.LocalTransform.Translation = glm::vec3(0.0f, 0.5f, 0.0f);
        flame.Config.Name = "Flame";
        flame.Config.MaxParticles = 400;
        flame.Config.EmissionRate = 60.0f;
        flame.Config.Duration = 5.0f;
        flame.Config.Looping = true;
        flame.Resources.TexturePath = "vfx/textures/flame.png";
        flame.Resources.UseTexture = true;
        flame.Config.Bursts.emplace_back(1.0f, 20, 40, 2, 0.5f, 0.9f);
        effect.Emitters.push_back(std::move(flame));

        // Emitter 2: Sparks (TriggerOnly)
        Kite::EmitterDefinition sparks;
        sparks.Id = "sparks-0002";
        sparks.Name = "Sparks";
        sparks.Enabled = true;
        sparks.TriggerOnly = true;
        sparks.LocalTransform.Translation = glm::vec3(0.0f, 1.0f, 0.0f);
        sparks.Config.Name = "Sparks";
        sparks.Config.MaxParticles = 150;
        sparks.Config.EmissionRate = 0.0f; // trigger only
        sparks.Config.Duration = 2.0f;
        sparks.Config.Looping = false;
        sparks.Config.Collision.Enabled = true;
        sparks.Config.Collision.Restitution = 0.6f;
        effect.Emitters.push_back(std::move(sparks));

        // Serialize to file
        Kite::VFXTests::ScopedTempDir tempDir;
        auto filePath = tempDir.Path / "campfire.kiteasset";
        std::vector<Kite::VFXDiagnostic> diags;
        bool saved = Kite::ParticleEffectSerializer::SerializeToFile(filePath.string(), effect, &diags);
        VFX_TEST_CHECK(saved, "ParticleEffectSerializer::SerializeToFile should succeed");

        // Deserialize from file
        Kite::ParticleEffectDefinition loaded;
        bool loadedOk = Kite::ParticleEffectSerializer::DeserializeFromFile(filePath.string(), loaded, &diags);
        VFX_TEST_CHECK(loadedOk, "ParticleEffectSerializer::DeserializeFromFile should succeed");

        // Verify roundtrip equivalence
        VFX_TEST_CHECK(loaded.SchemaVersion == 3, "Loaded SchemaVersion must be 3");
        VFX_TEST_CHECK(loaded.Name == "CampfireEffect", "Loaded Name must match");
        VFX_TEST_CHECK(loaded.Seed == 1337, "Loaded Seed must match");
        VFX_TEST_CHECK(loaded.Emitters.size() == 2, "Loaded Emitters count must be 2");

        VFX_TEST_CHECK(loaded.Emitters[0].Id == "flame-0001", "Emitter 0 ID must match");
        VFX_TEST_CHECK(loaded.Emitters[0].Name == "Flame", "Emitter 0 Name must match");
        VFX_TEST_CHECK(loaded.Emitters[0].Enabled == true, "Emitter 0 Enabled must match");
        VFX_TEST_CHECK(loaded.Emitters[0].TriggerOnly == false, "Emitter 0 TriggerOnly must match");
        VFX_TEST_CHECK(loaded.Emitters[0].Resources.TexturePath == "vfx/textures/flame.png", "Emitter 0 TexturePath must match");
        VFX_TEST_CHECK(loaded.Emitters[0].Config.MaxParticles == 400, "Emitter 0 MaxParticles must match");
        VFX_TEST_CHECK(loaded.Emitters[0].Config.Bursts.size() == 1, "Emitter 0 Bursts size must match");

        VFX_TEST_CHECK(loaded.Emitters[1].Id == "sparks-0002", "Emitter 1 ID must match");
        VFX_TEST_CHECK(loaded.Emitters[1].Name == "Sparks", "Emitter 1 Name must match");
        VFX_TEST_CHECK(loaded.Emitters[1].TriggerOnly == true, "Emitter 1 TriggerOnly must match");
        VFX_TEST_CHECK(loaded.Emitters[1].Config.Collision.Enabled == true, "Emitter 1 Collision.Enabled must match");

        VFX_TEST_CHECK(loaded == effect, "operator== must report loaded effect identical to source");

        return true;
    }

    bool TestLegacyV1Migration() {
        // Legacy SchemaVersion 1 and SchemaVersion 2 payloads must be rejected cleanly with zero silent fallback.
        const std::string legacyV1 =
            "ParticleEmitter {\n"
            "  name: \"LegacySmoke\"\n"
            "  maxParticles: 256\n"
            "  emissionRate: 18.0\n"
            "  texturePath: \"vfx/smoke.png\"\n"
            "}\n";
        Kite::ParticleEffectDefinition outDef;
        std::vector<Kite::VFXDiagnostic> diags;
        VFX_TEST_CHECK(!Kite::VFXAssetCodec::Deserialize(legacyV1, outDef, &diags),
                       "Legacy ParticleEmitter v1 block must be rejected in v3");
        VFX_TEST_CHECK(!diags.empty(), "Rejection emits diagnostic");

        const std::string legacyV2 =
            "ParticleEffect {\n"
            "  schemaVersion: 2\n"
            "  name: \"LegacyV2Effect\"\n"
            "  Emitter {\n    id: \"e0\"\n"
            "    name: \"Main\"\n"
            "  }\n"
            "}\n";
        diags.clear();
        VFX_TEST_CHECK(!Kite::VFXAssetCodec::Deserialize(legacyV2, outDef, &diags),
                       "SchemaVersion 2 payload must be rejected in v3");
        VFX_TEST_CHECK(!diags.empty() && diags.front().Code == "UNSUPPORTED_VERSION", "SchemaVersion 2 rejection emits UNSUPPORTED_VERSION");

        Kite::ParticleEffectDefinition v3Def = Kite::CreateDefaultParticleEffect("ModernSmoke");
        v3Def.Emitters[0].Config.MaxParticles = 256;
        v3Def.Emitters[0].Config.EmissionRate = 18.0f;
        v3Def.Emitters[0].Resources.TexturePath = "vfx/smoke.png";
        v3Def.Emitters[0].Resources.UseTexture = true;

        Kite::VFXTests::ScopedTempDir tempDir;
        auto filePath = tempDir.Path / "modern_smoke.kiteasset";
        VFX_TEST_CHECK(Kite::VFXAssetCodec::SaveToFile(filePath.string(), v3Def), "v3 file must save successfully");

        Kite::ParticleEffectDefinition loaded;
        diags.clear();
        VFX_TEST_CHECK(Kite::VFXAssetCodec::LoadFromFile(filePath.string(), loaded, nullptr, &diags),
                       "VFXAssetCodec loads canonical v3 asset");
        VFX_TEST_CHECK(loaded.SchemaVersion == 3, "Loaded effect schemaVersion must be 3");
        VFX_TEST_CHECK(loaded.Name == "ModernSmoke", "Loaded effect name matches");
        VFX_TEST_CHECK(loaded.Emitters.size() == 1, "Loaded effect contains 1 emitter");
        VFX_TEST_CHECK(loaded.Emitters[0].Config.MaxParticles == 256, "MaxParticles matches");
        VFX_TEST_APPROX_EQUAL(loaded.Emitters[0].Config.EmissionRate, 18.0f, 0.001f, "EmissionRate matches");
        VFX_TEST_CHECK(loaded.Emitters[0].Resources.TexturePath == "vfx/smoke.png", "Texture path matches");

        return true;
    }

    bool TestTransactionalSaveAndErrorPreservation() {
        Kite::ParticleEffectDefinition validEffect = Kite::CreateDefaultParticleEffect("Baseline");
        Kite::ParticleEffectDefinition targetEffect = validEffect;

        // Malformed DSL should fail and preserve targetEffect
        std::string badDsl = "InvalidRootBlock { bad syntax {";
        std::vector<Kite::VFXDiagnostic> diags;
        bool res1 = Kite::ParticleEffectSerializer::Deserialize(badDsl, targetEffect, &diags);
        VFX_TEST_CHECK(!res1, "Deserializing invalid DSL must return false");
        VFX_TEST_CHECK(targetEffect == validEffect, "Target effect must be left untouched on deserialization failure");
        VFX_TEST_CHECK(!diags.empty(), "Diagnostics must report the error");

        // Duplicate emitter IDs should fail validation and preserve targetEffect
        Kite::ParticleEffectDefinition dupEffect;
        dupEffect.SchemaVersion = 3;
        dupEffect.Name = "DupTest";
        Kite::EmitterDefinition e1; e1.Id = "dup-id"; e1.Name = "E1";
        Kite::EmitterDefinition e2; e2.Id = "dup-id"; e2.Name = "E2"; // duplicate ID!
        dupEffect.Emitters.push_back(e1);
        dupEffect.Emitters.push_back(e2);
        std::string dupDsl = Kite::ParticleEffectSerializer::Serialize(dupEffect);

        diags.clear();
        bool res2 = Kite::ParticleEffectSerializer::Deserialize(dupDsl, targetEffect, &diags);
        VFX_TEST_CHECK(!res2, "Deserializing duplicate emitter IDs must fail validation");
        VFX_TEST_CHECK(targetEffect == validEffect, "Target effect must remain untouched");

        return true;
    }

    bool TestSceneVFXRoundTrip() {
        auto scene = std::make_shared<Kite::Scene>();
        auto entity = scene->CreateEntity("CampfireSceneEntity");
        auto& vfx = entity.AddComponent<Kite::VFXComponent>();

        Kite::ParticleEffectDefinition def;
        def.SchemaVersion = 3;
        def.Name = "CampfireSceneEffect";

        Kite::EmitterDefinition e0;
        e0.Id = "flame-id";
        e0.Name = "FlameStack";
        e0.Config.Name = "FlameStack";
        e0.Config.MaxParticles = 500;
        e0.Config.EmissionRate = 45.0f;
        e0.Resources.TexturePath = "vfx/flame.png";
        def.Emitters.push_back(std::move(e0));

        Kite::EmitterDefinition e1;
        e1.Id = "smoke-id";
        e1.Name = "SmokeStack";
        e1.Config.Name = "SmokeStack";
        e1.Config.MaxParticles = 200;
        e1.Config.EmissionRate = 12.0f;
        e1.Resources.TexturePath = "vfx/smoke.png";
        def.Emitters.push_back(std::move(e1));

        vfx.SetInlineDefinition(def);
        vfx.SetParameterOverride("Intensity", Kite::VFXTypedValue::FromFloat(2.25f));
        vfx.SetMaterialOverride("flame-id", "materials/custom_flame.kiteasset", 77777ull);

        // Second entity: referenced asset
        auto refEntity = scene->CreateEntity("ReferencedVFX");
        auto& refVfx = refEntity.AddComponent<Kite::VFXComponent>();
        refVfx.SetReference(123456ull, "vfx/prefabs/torch.kiteasset");
        refVfx.SetParameterOverride("HueShift", Kite::VFXTypedValue::FromVec3({0.1f, 0.2f, 0.3f}));
        refVfx.SetMaterialOverride("torch-flame", "materials/torch_blue.kiteasset", 88888ull);

        // Serialize scene
        Kite::SceneSerializer serializer(scene.get());
        std::string sceneData = serializer.SerializeToString();
        VFX_TEST_CHECK(!sceneData.empty(), "Scene serialization must succeed");
        VFX_TEST_CHECK(sceneData.find("VFXComponent:") != std::string::npos, "Scene writes VFXComponent section");
        VFX_TEST_CHECK(sceneData.find("InlineEffectBegin:") != std::string::npos, "Inline effect uses BlockText");
        VFX_TEST_CHECK(sceneData.find("ParamOverride:") != std::string::npos, "ParamOverride written");
        VFX_TEST_CHECK(sceneData.find("MaterialOverride:") != std::string::npos, "MaterialOverride written");
        VFX_TEST_CHECK(sceneData.find("EffectData:") == std::string::npos &&
                       sceneData.find("EffectFallbackData:") == std::string::npos,
                       "Scene contains zero hex EffectData/EffectFallbackData blobs");

        // Deserialize scene
        auto loadedScene = std::make_shared<Kite::Scene>();
        Kite::SceneSerializer deserializer(loadedScene.get());
        bool deserialized = deserializer.DeserializeFromString(sceneData);
        VFX_TEST_CHECK(deserialized, "Scene deserialization must succeed");

        Kite::Entity loadedEnt{};
        Kite::Entity loadedRef{};
        auto tagView = loadedScene->GetRegistry().view<Kite::TagComponent>();
        for (auto entityID : tagView) {
            const auto& tag = tagView.get<Kite::TagComponent>(entityID);
            if (tag.Tag == "CampfireSceneEntity") {
                loadedEnt = Kite::Entity{ entityID, loadedScene.get() };
            } else if (tag.Tag == "ReferencedVFX") {
                loadedRef = Kite::Entity{ entityID, loadedScene.get() };
            }
        }

        VFX_TEST_CHECK(loadedEnt, "Entity CampfireSceneEntity must exist");
        VFX_TEST_CHECK(loadedEnt.HasComponent<Kite::VFXComponent>(), "Must have VFXComponent");
        auto& lVfx = loadedEnt.GetComponent<Kite::VFXComponent>();
        VFX_TEST_CHECK(lVfx.BindingMode == Kite::VFXBindingMode::Inline, "Inline binding mode must round-trip");
        VFX_TEST_CHECK(lVfx.InlineDefinition.Emitters.size() == 2, "Loaded entity must preserve 2 emitter definitions");
        VFX_TEST_CHECK(lVfx.InlineDefinition.Emitters[0].Name == "FlameStack", "Emitter 0 Name must match");
        VFX_TEST_CHECK(lVfx.InlineDefinition.Emitters[0].Resources.TexturePath == "vfx/flame.png", "Emitter 0 TexturePath must match");
        VFX_TEST_CHECK(lVfx.InlineDefinition.Emitters[1].Name == "SmokeStack", "Emitter 1 Name must match");
        VFX_TEST_CHECK(lVfx.InlineDefinition.Emitters[1].Resources.TexturePath == "vfx/smoke.png", "Emitter 1 TexturePath must match");
        VFX_TEST_APPROX_EQUAL(lVfx.InlineDefinition.Emitters[1].Config.EmissionRate, 12.0f, 0.001f, "Emitter 1 EmissionRate must match");
        VFX_TEST_CHECK(lVfx.ParameterOverrides.size() == 1 && lVfx.ParameterOverrides[0].ParamId == "Intensity", "Inline ParamOverride must match");
        VFX_TEST_CHECK(lVfx.MaterialOverrides.size() == 1 && lVfx.MaterialOverrides[0].MaterialPath == "materials/custom_flame.kiteasset",
                       "Inline MaterialOverride must match");

        VFX_TEST_CHECK(loadedRef, "Referenced entity must exist");
        auto& lRefVfx = loadedRef.GetComponent<Kite::VFXComponent>();
        VFX_TEST_CHECK(lRefVfx.BindingMode == Kite::VFXBindingMode::Reference, "Reference binding mode must round-trip");
        VFX_TEST_CHECK(static_cast<uint64_t>(lRefVfx.EffectAsset) == 123456ull, "EffectAsset UUID must be preserved");
        VFX_TEST_CHECK(lRefVfx.AssetPath == "vfx/prefabs/torch.kiteasset", "Referenced AssetPath must be preserved");
        VFX_TEST_CHECK(lRefVfx.ParameterOverrides.size() == 1 && lRefVfx.ParameterOverrides[0].ParamId == "HueShift", "Reference ParamOverride preserved");
        VFX_TEST_CHECK(lRefVfx.MaterialOverrides.size() == 1 && lRefVfx.MaterialOverrides[0].MaterialPath == "materials/torch_blue.kiteasset",
                       "Reference MaterialOverride preserved");

        return true;
    }

    bool TestReferenceVFXAssetsRoundTrip() {
        // 1. Author and save Campfire_v2.kiteasset
        {
            Kite::ParticleEffectDefinition campfire;
            campfire.SchemaVersion = 3;
            campfire.Name = "Campfire_v2";
            campfire.Seed = 42;

            Kite::EmitterDefinition flame;
            flame.Id = "flame-emitter";
            flame.Name = "Flame";
            flame.Enabled = true;
            flame.Config.Name = "Flame";
            flame.Config.BlendMode = Kite::ParticleBlendMode::Additive;
            flame.Config.Shape.Type = Kite::ParticleEmitterShapeType::Cone;
            flame.Config.Shape.ConeAngle = 0.25f;
            flame.Config.Shape.Radius = 0.2f;
            flame.Config.EmissionRate = 50.0f;
            flame.Config.Lifetime = { 0.8f, 1.4f };
            flame.Config.InitialSpeed = { 2.0f, 4.0f };
            flame.Config.StartSize = { 0.3f, 0.5f };
            flame.Config.EndSize = { 0.1f, 0.2f };
            flame.Config.ColorOverLifetime = Kite::ColorGradient(
                glm::vec4(1.0f, 0.8f, 0.2f, 1.0f),
                glm::vec4(0.9f, 0.2f, 0.05f, 0.0f)
            );
            flame.Resources.TexturePath = "Assets/Textures/Particles/Flame.png";
            flame.Resources.UseTexture = true;
            Kite::SubEmitterConfig sub(Kite::SubEmitterTrigger::Death, "sparks-emitter", 3, 0.8f);
            sub.InheritColor = true;
            sub.InheritVelocity = true;
            flame.Config.SubEmitters.push_back(sub);
            campfire.Emitters.push_back(std::move(flame));

            Kite::EmitterDefinition smoke;
            smoke.Id = "smoke-emitter";
            smoke.Name = "Smoke";
            smoke.Enabled = true;
            smoke.Config.Name = "Smoke";
            smoke.Config.BlendMode = Kite::ParticleBlendMode::AlphaBlend;
            smoke.Config.Shape.Type = Kite::ParticleEmitterShapeType::Cone;
            smoke.Config.Shape.ConeAngle = 0.35f;
            smoke.Config.Shape.Radius = 0.3f;
            smoke.Config.EmissionRate = 25.0f;
            smoke.Config.Lifetime = { 2.0f, 3.5f };
            smoke.Config.InitialSpeed = { 1.0f, 2.2f };
            smoke.Config.StartSize = { 0.4f, 0.7f };
            smoke.Config.EndSize = { 1.8f, 2.5f };
            smoke.Config.Buoyancy = 1.5f;
            smoke.Config.CurlNoise.Strength = 0.8f;
            smoke.Config.CurlNoise.Frequency = 0.5f;
            smoke.Config.CurlNoise.Octaves = 2;
            smoke.Config.ColorOverLifetime = Kite::ColorGradient(
                glm::vec4(0.3f, 0.3f, 0.32f, 0.6f),
                glm::vec4(0.15f, 0.15f, 0.18f, 0.0f)
            );
            smoke.Resources.TexturePath = "Assets/Textures/Particles/Smoke.png";
            smoke.Resources.UseTexture = true;
            campfire.Emitters.push_back(std::move(smoke));

            Kite::EmitterDefinition sparks;
            sparks.Id = "sparks-emitter";
            sparks.Name = "Sparks";
            sparks.Enabled = true;
            sparks.TriggerOnly = true;
            sparks.Config.Name = "Sparks";
            sparks.Config.BlendMode = Kite::ParticleBlendMode::Additive;
            sparks.Config.Shape.Type = Kite::ParticleEmitterShapeType::Sphere;
            sparks.Config.Shape.Radius = 0.1f;
            sparks.Config.EmissionRate = 0.0f;
            sparks.Config.Lifetime = { 0.6f, 1.2f };
            sparks.Config.InitialSpeed = { 2.5f, 5.0f };
            sparks.Config.StartSize = { 0.05f, 0.08f };
            sparks.Config.EndSize = { 0.01f, 0.02f };
            sparks.Config.Collision.Enabled = true;
            sparks.Config.Collision.CollisionMode = Kite::ParticleCollisionMode::Floor;
            sparks.Config.Collision.FloorHeight = 0.0f;
            sparks.Config.Collision.Restitution = 0.65f;
            sparks.Config.Collision.Friction = 0.25f;
            sparks.Config.ColorOverLifetime = Kite::ColorGradient(
                glm::vec4(1.0f, 0.6f, 0.1f, 1.0f),
                glm::vec4(0.8f, 0.1f, 0.0f, 0.0f)
            );
            campfire.Emitters.push_back(std::move(sparks));

            Kite::VFXTests::ScopedTempDir fixtureDir;
            std::filesystem::path campfirePath = fixtureDir.Path / "Campfire_v2.kiteasset";
            VFX_TEST_CHECK(Kite::ParticleEffectSerializer::SerializeToFile(campfirePath.string(), campfire), "Serialize Campfire_v2.kiteasset");

            Kite::ParticleEffectDefinition loadedCampfire;
            VFX_TEST_CHECK(Kite::ParticleEffectSerializer::DeserializeFromFile(campfirePath.string(), loadedCampfire), "Deserialize Campfire_v2.kiteasset");
            VFX_TEST_CHECK(loadedCampfire.Emitters.size() == 3, "Campfire has 3 emitters");
            std::vector<std::string> errors;
            VFX_TEST_CHECK(Kite::ValidateSubEmitterGraph(loadedCampfire, errors), "Campfire sub-emitter graph is valid DAG");
        }

        // 2. Author and save CollisionSparks.kiteasset
        {
            Kite::ParticleEffectDefinition collisionSparks;
            collisionSparks.SchemaVersion = 3;
            collisionSparks.Name = "CollisionSparks";
            collisionSparks.Seed = 101;

            Kite::EmitterDefinition flash;
            flash.Id = "flash";
            flash.Name = "Flash";
            flash.Enabled = true;
            flash.Config.Name = "Flash";
            flash.Config.BlendMode = Kite::ParticleBlendMode::Additive;
            flash.Config.EmissionRate = 0.0f;
            flash.Config.Bursts.emplace_back(0.0f, 1, 1, 1, 0.0f, 1.0f);
            flash.Config.Lifetime = { 0.08f, 0.08f };
            flash.Config.StartSize = { 0.8f, 0.8f };
            flash.Config.EndSize = { 0.0f, 0.0f };
            collisionSparks.Emitters.push_back(std::move(flash));

            Kite::EmitterDefinition debris;
            debris.Id = "debris";
            debris.Name = "DebrisSparks";
            debris.Enabled = true;
            debris.Config.Name = "DebrisSparks";
            debris.Config.BlendMode = Kite::ParticleBlendMode::Additive;
            debris.Config.EmissionRate = 0.0f;
            debris.Config.Bursts.emplace_back(0.0f, 30, 50, 1, 0.0f, 1.0f);
            debris.Config.Lifetime = { 0.8f, 1.5f };
            debris.Config.InitialSpeed = { 3.0f, 7.0f };
            debris.Config.GravityModifier = 1.2f;
            debris.Config.Collision.Enabled = true;
            debris.Config.Collision.CollisionMode = Kite::ParticleCollisionMode::Floor;
            debris.Config.Collision.FloorHeight = 0.0f;
            debris.Config.Collision.Restitution = 0.7f;
            debris.Config.Collision.Friction = 0.3f;
            collisionSparks.Emitters.push_back(std::move(debris));

            Kite::VFXTests::ScopedTempDir fixtureDir;
            std::filesystem::path sparksPath = fixtureDir.Path / "CollisionSparks.kiteasset";
            VFX_TEST_CHECK(Kite::ParticleEffectSerializer::SerializeToFile(sparksPath.string(), collisionSparks), "Serialize CollisionSparks.kiteasset");

            Kite::ParticleEffectDefinition loadedSparks;
            VFX_TEST_CHECK(Kite::ParticleEffectSerializer::DeserializeFromFile(sparksPath.string(), loadedSparks), "Deserialize CollisionSparks.kiteasset");
            VFX_TEST_CHECK(loadedSparks.Emitters.size() == 2, "CollisionSparks has 2 emitters");
        }

        // 3. Author and save VehicleBackfire.kiteasset
        {
            Kite::ParticleEffectDefinition backfire;
            backfire.SchemaVersion = 3;
            backfire.Name = "VehicleBackfire";
            backfire.Seed = 202;

            Kite::EmitterDefinition flameJet;
            flameJet.Id = "flame-jet";
            flameJet.Name = "FlameJet";
            flameJet.Enabled = true;
            flameJet.Config.Name = "FlameJet";
            flameJet.Config.BlendMode = Kite::ParticleBlendMode::Additive;
            flameJet.Config.Shape.Type = Kite::ParticleEmitterShapeType::Cone;
            flameJet.Config.Shape.ConeAngle = 0.15f;
            flameJet.Config.EmissionRate = 0.0f;
            flameJet.Config.Bursts.emplace_back(0.0f, 25, 35, 1, 0.0f, 1.0f);
            flameJet.Config.Lifetime = { 0.1f, 0.2f };
            flameJet.Config.InitialSpeed = { 8.0f, 15.0f };
            backfire.Emitters.push_back(std::move(flameJet));

            Kite::EmitterDefinition smokePuff;
            smokePuff.Id = "smoke-puff";
            smokePuff.Name = "SmokePuff";
            smokePuff.Enabled = true;
            smokePuff.Config.Name = "SmokePuff";
            smokePuff.Config.BlendMode = Kite::ParticleBlendMode::AlphaBlend;
            smokePuff.Config.EmissionRate = 0.0f;
            smokePuff.Config.Bursts.emplace_back(0.05f, 15, 25, 1, 0.0f, 1.0f);
            smokePuff.Config.Lifetime = { 1.0f, 1.8f };
            smokePuff.Config.Drag = 0.4f;
            smokePuff.Config.Buoyancy = 0.5f;
            backfire.Emitters.push_back(std::move(smokePuff));

            Kite::VFXTests::ScopedTempDir fixtureDir;
            std::filesystem::path backfirePath = fixtureDir.Path / "VehicleBackfire.kiteasset";
            VFX_TEST_CHECK(Kite::ParticleEffectSerializer::SerializeToFile(backfirePath.string(), backfire), "Serialize VehicleBackfire.kiteasset");

            Kite::ParticleEffectDefinition loadedBackfire;
            VFX_TEST_CHECK(Kite::ParticleEffectSerializer::DeserializeFromFile(backfirePath.string(), loadedBackfire), "Deserialize VehicleBackfire.kiteasset");
            VFX_TEST_CHECK(loadedBackfire.Emitters.size() == 2, "VehicleBackfire has 2 emitters");
        }

        return true;
    }
}

static bool TestProductionEffectAdapters() {
    Kite::VFXTests::ScopedTempDir temp;
    auto effect = Kite::CreateDefaultParticleEffect("Adapter round trip");
    effect.Seed = 90210;
    auto& emitter = effect.Emitters[0];
    emitter.Id = "stable-primary";
    emitter.TriggerOnly = true;
    emitter.LocalTransform.Translation = {1, 2, 3};
    emitter.LocalTransform.Scale = {2, 3, 4};
    emitter.Resources = {"retained-disabled.png", "retained-normal.png", "test.kiteasset", false, false};
    emitter.Config.Drag = 0.765f;
    emitter.Config.SizeOverLifetime.SetCubicBezier(0, 0.5f, 0.8f, 1);
    emitter.Config.SizeOverLifetime.P1.x = 0.08f;
    emitter.Config.SizeOverLifetime.P2.x = 0.91f;
    emitter.Config.SpeedOverLifetime.Keyframes = {{0, 0.25f}, {0.3f, 0.8f}, {1, 1}};
    emitter.Config.Bursts.emplace_back(0.2f, 3, 3, 2, 0.5f, 1.0f);
    auto file = temp.Path / "effect.kiteasset";
    VFX_TEST_CHECK(Kite::ParticleEffectSerializer::SerializeToFile(file.string(), effect), "Write fixture");
    auto scene = std::make_shared<Kite::Scene>();
    Kite::VFXResourceCache localCache;
    scene->GetVFXSystem().SetResourceCache(&localCache);
    auto entity = scene->CreateEntity("Effect");
    auto& comp = entity.AddComponent<Kite::VFXComponent>();
    comp.SetReference(0, file.string());
    const auto h = scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(entity));
    const auto* inst = scene->GetVFXSystem().GetInstance(h);
    VFX_TEST_CHECK(inst != nullptr && !inst->Emitters.empty(), "Load through SceneVFXSystem");
    VFX_TEST_CHECK(Kite::ParticleEffectSerializer::Serialize(inst->EffectiveDefinition) == Kite::ParticleEffectSerializer::Serialize(effect),
                   "Resolved instance preserves all authored fields");
    VFX_TEST_CHECK(!inst->Emitters[0].System->IsEmitting(), "Trigger-only target does not emit continuously");
    VFX_TEST_CHECK(inst->Emitters[0].System->GetSeed() == Kite::HashEmitterSeed(effect.Seed, emitter.Id),
                   "Seed follows effect and stable identity");
    auto sceneFile = temp.Path / "effect.kitescene";
    VFX_TEST_CHECK(Kite::SceneSerializer(scene.get()).Serialize(sceneFile), "Write scene");
    auto reopened = std::make_shared<Kite::Scene>();
    reopened->GetVFXSystem().SetResourceCache(&localCache);
    VFX_TEST_CHECK(Kite::SceneSerializer(reopened.get()).Deserialize(sceneFile), "Read scene");
    auto view = reopened->GetRegistry().view<Kite::VFXComponent>();
    VFX_TEST_CHECK(view.begin() != view.end(), "Effect component restored");
    const auto h2 = reopened->GetVFXSystem().EnsureInstance(*reopened, *view.begin());
    const auto* inst2 = reopened->GetVFXSystem().GetInstance(h2);
    VFX_TEST_CHECK(inst2 != nullptr &&
                   Kite::ParticleEffectSerializer::Serialize(inst2->EffectiveDefinition) == Kite::ParticleEffectSerializer::Serialize(effect),
                   "Scene preserves complete definition and disabled resources");
    return true;
}

static bool TestSharedReferenceVersusUniqueStorage() {
    Kite::VFXTests::ScopedTempDir temp;
    auto definition = Kite::CreateDefaultParticleEffect("Shared");
    auto asset = temp.Path / "shared.kiteasset";
    VFX_TEST_CHECK(Kite::ParticleEffectSerializer::SerializeToFile(asset.string(), definition),
                   "Write shared asset");
    auto scene = std::make_shared<Kite::Scene>();
    Kite::VFXResourceCache cacheA;
    scene->GetVFXSystem().SetResourceCache(&cacheA);
    auto entity = scene->CreateEntity("Reference");
    auto& component = entity.AddComponent<Kite::VFXComponent>();
    component.SetReference(0, asset.string());
    const auto hA = scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(entity));
    VFX_TEST_CHECK(hA.IsValid(), "Bind reference");
    const auto referencedScene = Kite::SceneSerializer(scene.get()).SerializeToString();

    definition.Emitters[0].Config.EmissionRate = 321;
    VFX_TEST_CHECK(Kite::ParticleEffectSerializer::SerializeToFile(asset.string(), definition),
                   "Change shared source");
    auto loaded = std::make_shared<Kite::Scene>();
    Kite::VFXResourceCache cacheB;
    loaded->GetVFXSystem().SetResourceCache(&cacheB);
    VFX_TEST_CHECK(Kite::SceneSerializer(loaded.get()).DeserializeFromString(referencedScene),
                   "Reload reference scene");
    auto view = loaded->GetRegistry().view<Kite::VFXComponent>();
    auto& reference = view.get<Kite::VFXComponent>(*view.begin());
    const auto hB = loaded->GetVFXSystem().EnsureInstance(*loaded, *view.begin());
    const auto* instB = loaded->GetVFXSystem().GetInstance(hB);
    VFX_TEST_CHECK(instB != nullptr && instB->EffectiveDefinition.Emitters[0].Config.EmissionRate == 321,
                   "Reference follows current shared asset, not an inline snapshot");

    reference.MakeUnique(instB->EffectiveDefinition);
    const auto uniqueScene = Kite::SceneSerializer(loaded.get()).SerializeToString();
    definition.Emitters[0].Config.EmissionRate = 456;
    VFX_TEST_CHECK(Kite::ParticleEffectSerializer::SerializeToFile(asset.string(), definition),
                   "Change shared source again");
    auto unique = std::make_shared<Kite::Scene>();
    VFX_TEST_CHECK(Kite::SceneSerializer(unique.get()).DeserializeFromString(uniqueScene),
                   "Reload unique scene");
    auto uniqueView = unique->GetRegistry().view<Kite::VFXComponent>();
    VFX_TEST_CHECK(uniqueView.get<Kite::VFXComponent>(*uniqueView.begin()).InlineDefinition.Emitters[0].Config.EmissionRate ==
                       321,
                   "Make Unique retains authored values independently");

    std::filesystem::remove(asset);
    auto missing = std::make_shared<Kite::Scene>();
    Kite::VFXResourceCache cacheMissing;
    missing->GetVFXSystem().SetResourceCache(&cacheMissing);
    VFX_TEST_CHECK(Kite::SceneSerializer(missing.get()).DeserializeFromString(referencedScene),
                   "Missing reference scene still deserializes");
    auto missingView = missing->GetRegistry().view<Kite::VFXComponent>();
    auto& missingComp = missingView.get<Kite::VFXComponent>(*missingView.begin());
    const auto hMissing = missing->GetVFXSystem().EnsureInstance(*missing, *missingView.begin());
    VFX_TEST_CHECK(!hMissing.IsValid() && missingComp.MissingAssetError && !missingComp.LastDiagnostic.empty() &&
                   missing->GetVFXSystem().GetTotalActiveParticleCount() == 0,
                   "Missing reference reports deterministic error with zero hidden fallback");
    return true;
}

static bool TestLegacyCodecRetainsCompleteCurves() {
    Kite::ParticleEffectDefinition sourceDef = Kite::CreateDefaultParticleEffect("CurveEffect");
    auto& source = sourceDef.Emitters[0].Config;
    source.SizeOverLifetime.SetEaseIn(0, 1);
    source.SizeOverLifetime.P1.x = 0.05f;
    source.SpeedOverLifetime.SetEaseOut(0, 1);
    source.AlphaOverLifetime.Keyframes = {{0, 0}, {0.2f, 0.8f}, {1, 1}};
    auto text = Kite::VFXAssetCodec::Serialize(sourceDef);
    Kite::ParticleEffectDefinition restoredDef;
    VFX_TEST_CHECK(Kite::VFXAssetCodec::Deserialize(text, restoredDef) && restoredDef.Emitters.size() == 1,
                   "Read v3 effect curve container");
    VFX_TEST_CHECK(Kite::ParticleEmitterConfigsEqual(source, restoredDef.Emitters[0].Config),
                   "VFXAssetCodec v3 retains complete Bezier and keyframe curves");
    auto multi = sourceDef;
    multi.Emitters.push_back(multi.Emitters.front());
    multi.Emitters.back().Id = "second";
    Kite::ParticleEffectDefinition restoredMulti;
    VFX_TEST_CHECK(Kite::VFXAssetCodec::Deserialize(Kite::VFXAssetCodec::Serialize(multi), restoredMulti) &&
                       restoredMulti.Emitters.size() == 2,
                   "Multi-emitter v3 effect round-trips cleanly");
    return true;
}

static bool TestDisabledModuleStateIsAuthored() {
    auto effect = Kite::CreateDefaultParticleEffect();
    auto &config = effect.Emitters[0].Config;
    config.LightingEnabled = false;
    config.WrapLighting = 0.73f;
    config.ScatteringFactor = 0.61f;
    config.NormalMapStrength = 1.7f;
    config.CurlNoise.Enabled = false;
    config.CurlNoise.Lacunarity = 3.4f;
    config.CurlNoise.Persistence = 0.2f;
    config.CurlNoise.ScrollSpeed = {1, 2, 3};
    config.Collision.Enabled = false;
    config.Collision.FloorHeight = -4;
    config.Collision.Planes.emplace_back(glm::vec3(0, 1, 0), -2.0f);
    config.Collision.Boxes.emplace_back(glm::vec3(-2), glm::vec3(2));
    config.Wind = {0, 0, 0};
    config.WindInfluence = 0.81f;
    config.BurstCount = 0;
    config.BurstInterval = 0.9f;
    config.Shape.Type = Kite::ParticleEmitterShapeType::Point;
    config.Shape.MeshPath = "retained.obj";
    config.Shape.ConeAngle = 0.25f;
    config.Shape.BoxExtents = {2, 3, 4};
    config.Shape.LineLength = 3;
    config.NearFadeEnabled = false;
    config.NearFadeStart = 3;
    config.NearFadeEnd = 4;
    config.FarFadeEnabled = false;
    config.FarFadeStart = 60;
    config.FarFadeEnd = 80;
    config.ForceFields = {Kite::ParticleForceField::CreateWind({1, 0, 0}, 4, 0.3f, 2, 0.5f),
                          Kite::ParticleForceField::CreateVortex({1, 2, 3}, {0, 1, 0}, 5, 2, 3, 4)};
    config.MaterialAsset = 1234567890123456789ull;
    Kite::ParticleEffectDefinition restored;
    VFX_TEST_CHECK(Kite::ParticleEffectSerializer::Deserialize(
                       Kite::ParticleEffectSerializer::Serialize(effect), restored),
                   "Disabled modules deserialize");
    const auto &loaded = restored.Emitters[0].Config;
    VFX_TEST_CHECK(loaded.WrapLighting == config.WrapLighting &&
                       loaded.CurlNoise.ScrollSpeed == config.CurlNoise.ScrollSpeed,
                   "Disabled lighting/noise values retained");
    VFX_TEST_CHECK(loaded.Collision.Planes.size() == 1 && loaded.Collision.Boxes.size() == 1,
                   "Disabled collision geometry retained");
    VFX_TEST_CHECK(loaded.Shape.MeshPath == config.Shape.MeshPath &&
                       loaded.Shape.BoxExtents == config.Shape.BoxExtents,
                   "Inactive shape parameters retained");
    VFX_TEST_CHECK(loaded.ForceFields.size() == 2 && loaded.ForceFields[1].RadialSuction == 3,
                   "Full force-field modules retained");
    VFX_TEST_CHECK(loaded.MaterialAsset == config.MaterialAsset &&
                       loaded.BurstInterval == config.BurstInterval,
                   "Full-width identity and disabled burst timing retained");
    VFX_TEST_CHECK(Kite::ParticleEmitterConfigsEqual(config, loaded), "Complete canonical state matches");
    return true;
}

static bool TestAssemblyAndPrefabVFXRoundTrip() {
    Kite::VFXTests::ScopedTempDir temp;
    auto scene = std::make_shared<Kite::Scene>();

    auto root = scene->CreateEntity("VFXAssemblyRoot");
    auto& rootVfx = root.AddComponent<Kite::VFXComponent>();
    rootVfx.SetReference(Kite::UUID(555ull), "vfx/torch.kiteasset");
    rootVfx.Active = true;
    rootVfx.AutoPlay = false;
    rootVfx.SeedOverride = 99u;
    rootVfx.MaxRenderDistance = 120.0f;
    rootVfx.SetParameterOverride("SparkRate", Kite::VFXTypedValue::FromFloat(42.0f));
    rootVfx.SetMaterialOverride("main", "materials/spark.kiteasset", 666ull);

    auto child = scene->CreateEntity("VFXCharChild");
    auto& hcChild = child.GetComponent<Kite::HierarchyComponent>();
    hcChild.Parent = static_cast<entt::entity>(root);
    root.GetComponent<Kite::HierarchyComponent>().Children.push_back(static_cast<entt::entity>(child));
    Kite::CharacterVFXConfig cvCfg;
    cvCfg.StrideLength = 1.75f;
    cvCfg.FootstepEffectAsset = Kite::UUID(777ull);
    cvCfg.FootstepEffectPath = "vfx/step.kiteasset";
    cvCfg.LandingEffectAsset = Kite::UUID(888ull);
    cvCfg.LandingEffectPath = "vfx/land.kiteasset";
    child.AddComponent<Kite::CharacterVFXComponent>(cvCfg);

    const auto asmPath = temp.Path / "vfx_kit.kiteasset";
    const auto asmCopyPath = temp.Path / "vfx_kit_saved.kiteasset";
    VFX_TEST_CHECK(Kite::PrefabSerializer::Serialize(asmPath, root), "Serialize VFX prefab");

    std::ifstream in(asmPath);
    std::string asmText((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    VFX_TEST_CHECK(asmText.find("VFXComponent") != std::string::npos, "Prefab contains VFXComponent");
    VFX_TEST_CHECK(asmText.find("vfx/torch.kiteasset") != std::string::npos, "Prefab writes EffectPath");
    VFX_TEST_CHECK(asmText.find("SparkRate") != std::string::npos, "Prefab writes ParamOverride");
    VFX_TEST_CHECK(asmText.find("materials/spark.kiteasset") != std::string::npos,
                   "Prefab writes MaterialOverride");
    VFX_TEST_CHECK(asmText.find("CharacterVFXComponent") != std::string::npos, "Prefab writes CharacterVFXComponent");
    VFX_TEST_CHECK(asmText.find("EffectData:") == std::string::npos &&
                   asmText.find("EffectFallbackData:") == std::string::npos,
                   "Prefab contains zero hex fallback blobs");

    const auto loadedAsm = Kite::PrefabSerializer::LoadPrefabDocument(asmPath);
    const auto* bindingProp = loadedAsm.RootNode.FindProperty("VFXComponent", "BindingMode");
    VFX_TEST_CHECK(loadedAsm.IsValid && loadedAsm.RootNode.HasComponent("VFXComponent") &&
                   bindingProp && bindingProp->AsString() == "Reference" &&
                   loadedAsm.RootNode.Children.size() == 1 &&
                   loadedAsm.RootNode.Children[0].HasComponent("CharacterVFXComponent"),
                   "LoadPrefabDocument preserves VFX and CharacterVFX nodes");
    VFX_TEST_CHECK(Kite::PrefabSerializer::SavePrefabDocument(asmCopyPath, loadedAsm), "SavePrefabDocument succeeds");

    auto dstScene = std::make_shared<Kite::Scene>();
    auto spawnedRoot = Kite::PrefabSerializer::Deserialize(asmCopyPath, dstScene.get(), nullptr, {1.0f, 2.0f, 3.0f});
    VFX_TEST_CHECK(spawnedRoot && spawnedRoot.HasComponent<Kite::VFXComponent>() &&
                   spawnedRoot.HasComponent<Kite::PrefabInstanceComponent>(),
                   "Assembly Deserialize instantiates VFXComponent and PrefabInstanceComponent");
    const auto& dstVfx = spawnedRoot.GetComponent<Kite::VFXComponent>();
    VFX_TEST_CHECK(dstVfx.BindingMode == Kite::VFXBindingMode::Reference &&
                   static_cast<uint64_t>(dstVfx.EffectAsset) == 555ull &&
                   dstVfx.AssetPath == "vfx/torch.kiteasset" &&
                   !dstVfx.AutoPlay && dstVfx.SeedOverride == 99u &&
                   dstVfx.ParameterOverrides.size() == 1 && dstVfx.MaterialOverrides.size() == 1,
                   "Deserialized assembly VFXComponent retains all bindings and overrides");
    const auto& dstPic = spawnedRoot.GetComponent<Kite::PrefabInstanceComponent>();
    VFX_TEST_CHECK(dstPic.IsRoot && !dstPic.SourceAssetPath.empty(), "PrefabInstanceComponent tracks assembly source");

    bool foundChildChar = false;
    auto cvView = dstScene->GetRegistry().view<Kite::CharacterVFXComponent>();
    for (auto eId : cvView) {
        foundChildChar = true;
        const auto& c = cvView.get<Kite::CharacterVFXComponent>(eId).Config;
        VFX_TEST_CHECK(std::abs(c.StrideLength - 1.75f) < 0.001f &&
                       c.FootstepEffectPath == "vfx/step.kiteasset" &&
                       c.LandingEffectPath == "vfx/land.kiteasset",
                       "Deserialized child CharacterVFXComponent retains paths and config");
    }
    VFX_TEST_CHECK(foundChildChar, "Spawned hierarchy contains CharacterVFXComponent");

    // Verify SceneSerializer round-trip of stamped PrefabInstance + VFX
    const std::string stampedSceneText = Kite::SceneSerializer(dstScene.get()).SerializeToString();
    auto reopenedScene = std::make_shared<Kite::Scene>();
    VFX_TEST_CHECK(Kite::SceneSerializer(reopenedScene.get()).DeserializeFromString(stampedSceneText),
                   "Scene containing PrefabInstanceComponent + VFXComponent round-trips");
    auto picView = reopenedScene->GetRegistry().view<Kite::PrefabInstanceComponent, Kite::VFXComponent>();
    VFX_TEST_CHECK(picView.begin() != picView.end(), "Reopened scene preserves PrefabInstanceComponent + VFXComponent");
    return true;
}

static bool TestRelocateVFXSceneAndCacheFlyweightIsolation() {
    Kite::VFXTests::ScopedTempDir temp;
    std::filesystem::create_directories(temp.Path / "vfx");
    std::filesystem::create_directories(temp.Path / "materials");
    Kite::Tests::ScopedAssetTestRoot scopedRoot(temp.Path);

    const auto oldEffectAbs = temp.Path / "vfx/old_fire.kiteasset";
    const auto newEffectAbs = temp.Path / "vfx/moved_fire.kiteasset";
    const auto oldMatAbs = temp.Path / "materials/old_flame.kiteasset";
    const auto scenePath = temp.Path / "relocate_test.kitescene";

    auto def = Kite::CreateDefaultParticleEffect("RelocateFire");
    uint64_t assetUuid = 0;
    VFX_TEST_CHECK(Kite::VFXAssetCodec::SaveToFile(oldEffectAbs.string(), def, &assetUuid) && assetUuid != 0,
                   "Write VFX asset for relocate");
    {
        std::ofstream matOut(oldMatAbs, std::ios::binary);
        matOut << "KiteAsset\nschemaVersion: 1\nassetType: Material\n";
    }
    Kite::AssetManager::Sync();

    {
        auto srcScene = std::make_shared<Kite::Scene>();
        auto e = srcScene->CreateEntity("RelocatedTorch");
        auto& vfx = e.AddComponent<Kite::VFXComponent>();
        vfx.SetReference(Kite::UUID(assetUuid), "vfx/old_fire.kiteasset");
        vfx.SetMaterialOverride("emitter-0", "materials/old_flame.kiteasset", 0);

        auto cEnt = srcScene->CreateEntity("RelocatedChar");
        Kite::CharacterVFXConfig cvCfg;
        cvCfg.FootstepEffectAsset = Kite::UUID(assetUuid);
        cvCfg.FootstepEffectPath = "vfx/old_fire.kiteasset";
        cEnt.AddComponent<Kite::CharacterVFXComponent>(cvCfg);
        VFX_TEST_CHECK(Kite::SceneSerializer(srcScene.get()).Serialize(scenePath), "Save scene referencing VFX asset");
    }

    std::string relocErr;
    VFX_TEST_CHECK(Kite::AssetManager::RelocateAsset(oldEffectAbs, newEffectAbs, &relocErr), "Relocate VFX asset");
    VFX_TEST_CHECK(!std::filesystem::exists(oldEffectAbs) && std::filesystem::exists(newEffectAbs),
                   "Relocate moved file on disk");

    auto relocatedScene = std::make_shared<Kite::Scene>();
    VFX_TEST_CHECK(Kite::SceneSerializer(relocatedScene.get()).Deserialize(scenePath), "Load relocated scene");
    auto vfxView = relocatedScene->GetRegistry().view<Kite::VFXComponent>();
    VFX_TEST_CHECK(vfxView.begin() != vfxView.end(), "Relocated VFX entity exists");
    const auto& relVfx = vfxView.get<Kite::VFXComponent>(*vfxView.begin());
    VFX_TEST_CHECK(static_cast<uint64_t>(relVfx.EffectAsset) == assetUuid &&
                   relVfx.AssetPath == "vfx/moved_fire.kiteasset",
                   "Relocate rewrote EffectRef while preserving AF-01 UUID");
    auto cvView = relocatedScene->GetRegistry().view<Kite::CharacterVFXComponent>();
    VFX_TEST_CHECK(cvView.begin() != cvView.end() &&
                   cvView.get<Kite::CharacterVFXComponent>(*cvView.begin()).Config.FootstepEffectPath == "vfx/moved_fire.kiteasset",
                   "Relocate rewrote FootstepEffectPath in scene");

    // Flyweight VFXAssetRecord sharing & Play/Stop runtime isolation across entities and Scene::Copy
    Kite::VFXResourceCache localCache;
    auto baseScene = std::make_shared<Kite::Scene>();
    baseScene->GetVFXSystem().SetResourceCache(&localCache);

    auto entA = baseScene->CreateEntity("TorchA");
    auto& compA = entA.AddComponent<Kite::VFXComponent>();
    compA.AutoPlay = false;
    compA.SetReference(Kite::UUID(assetUuid), "vfx/moved_fire.kiteasset");

    auto entB = baseScene->CreateEntity("TorchB");
    auto& compB = entB.AddComponent<Kite::VFXComponent>();
    compB.AutoPlay = false;
    compB.SetReference(Kite::UUID(assetUuid), "vfx/moved_fire.kiteasset");

    const auto hA = baseScene->GetVFXSystem().EnsureInstance(*baseScene, static_cast<entt::entity>(entA));
    const auto hB = baseScene->GetVFXSystem().EnsureInstance(*baseScene, static_cast<entt::entity>(entB));
    const auto* instA = baseScene->GetVFXSystem().GetInstance(hA);
    const auto* instB = baseScene->GetVFXSystem().GetInstance(hB);
    VFX_TEST_CHECK(instA && instB && instA->SharedRecord &&
                   instA->SharedRecord.get() == instB->SharedRecord.get(),
                   "Two referenced entities share the same VFXAssetRecord flyweight");
    VFX_TEST_CHECK(localCache.GetCacheHits() >= 1, "Second entity hit VFXResourceCache");

    auto copiedScene = Kite::Scene::Copy(baseScene);
    copiedScene->GetVFXSystem().SetResourceCache(&localCache);
    auto copyView = copiedScene->GetRegistry().view<Kite::VFXComponent>();
    std::vector<Kite::VFXInstanceHandle> copyHandles;
    for (auto eId : copyView) {
        copyHandles.push_back(copiedScene->GetVFXSystem().EnsureInstance(*copiedScene, eId));
    }
    VFX_TEST_CHECK(copyHandles.size() == 2, "Scene::Copy preserved both VFX entities");
    const auto* copyInst0 = copiedScene->GetVFXSystem().GetInstance(copyHandles[0]);
    VFX_TEST_CHECK(copyInst0 && copyInst0->SharedRecord.get() == instA->SharedRecord.get() &&
                   copyInst0->Emitters[0].System != instA->Emitters[0].System,
                   "Scene::Copy shares immutable flyweight record while owning independent ParticleSystem pools");

    baseScene->GetVFXSystem().Play(hA);
    baseScene->GetVFXSystem().EmitBurst(hA, 15);
    VFX_TEST_CHECK(baseScene->GetVFXSystem().GetActiveParticleCount(hA) == 15 &&
                   baseScene->GetVFXSystem().GetActiveParticleCount(hB) == 0 &&
                   copiedScene->GetVFXSystem().GetTotalActiveParticleCount() == 0,
                   "Play/EmitBurst on TorchA leaves TorchB and copiedScene isolated at 0 particles");
    return true;
}

static bool TestMountedPakVFXReferenceAndMissingAssetFailure() {
    Kite::VFXTests::ScopedTempDir temp;
    const auto loosePath = temp.Path / "smoke_pak.kiteasset";
    const auto pakPath = temp.Path / "persist_vfx.kitepak";
    uint64_t pakUUID = 0;

    auto def = Kite::CreateDefaultParticleEffect("PakSmoke");
    VFX_TEST_CHECK(Kite::VFXAssetCodec::SaveToFile(loosePath.string(), def, &pakUUID) && pakUUID != 0,
                   "Write loose VFX asset for pak");
    {
        Kite::PackageWriter writer;
        VFX_TEST_CHECK(writer.Begin(pakPath), "Begin .kitepak");
        VFX_TEST_CHECK(writer.AddFile("test_persist_pak/vfx/smoke.kiteasset", loosePath, Kite::UUID(pakUUID), 0),
                       "Add VFX asset to .kitepak");
        VFX_TEST_CHECK(writer.Finish(), "Finish .kitepak");
    }
    VFX_TEST_CHECK(Kite::FileSystem::MountPackage(pakPath), "Mount VFX .kitepak");

    Kite::VFXResourceCache pakCache;
    auto scene = std::make_shared<Kite::Scene>();
    scene->GetVFXSystem().SetResourceCache(&pakCache);

    auto pakEnt = scene->CreateEntity("PakVFX");
    auto& pakComp = pakEnt.AddComponent<Kite::VFXComponent>();
    pakComp.SetReference(Kite::UUID(pakUUID), "test_persist_pak/vfx/smoke.kiteasset");
    const auto hPak = scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(pakEnt));
    VFX_TEST_CHECK(hPak.IsValid() && !pakComp.MissingAssetError, "Mounted .kitepak Reference instantiates cleanly");
    scene->GetVFXSystem().EmitBurst(hPak, 12);
    VFX_TEST_CHECK(scene->GetVFXSystem().GetActiveParticleCount(hPak) == 12,
                   "Mounted .kitepak Reference simulates particles");

    // Missing reference must fail deterministically with zero hidden fallback
    auto missingEnt = scene->CreateEntity("MissingPakVFX");
    auto& missingComp = missingEnt.AddComponent<Kite::VFXComponent>();
    missingComp.SetReference(Kite::UUID(0), "test_persist_pak/vfx/nonexistent.kiteasset");
    const auto hMissing = scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(missingEnt));
    VFX_TEST_CHECK(!hMissing.IsValid() && missingComp.MissingAssetError && !missingComp.LastDiagnostic.empty(),
                   "Missing Reference sets MissingAssetError and diagnostic with no fallback instance");
    return true;
}

static bool TestBlackboardInstanceOverridesAndLiveReload() {
    Kite::VFXTests::ScopedTempDir temp;
    const auto assetPath = (temp.Path / "blackboard_shared.kiteasset").string();

    auto def = Kite::CreateDefaultParticleEffect("BlackboardShared");
    const std::string emId = def.Emitters[0].Id;
    def.Emitters[0].Config.EmissionRate = 10.0f;
    def.ExposedParameters = {
        {"RateParam", "Rate", Kite::VFXValueType::Float, Kite::VFXTypedValue::FromFloat(10.0f), true, 0.0f, 500.0f, ""},
        {"TintParam", "Tint", Kite::VFXValueType::Color, Kite::VFXTypedValue::FromColor({1.0f, 1.0f, 1.0f, 1.0f}), false, 0.0f, 1.0f, ""},
        {"LitParam", "Lit", Kite::VFXValueType::Bool, Kite::VFXTypedValue::FromBool(false), false, 0.0f, 1.0f, ""},
        {"BurstParam", "Burst", Kite::VFXValueType::Int, Kite::VFXTypedValue::FromInt(5), false, 0.0f, 1.0f, ""},
        {"WindParam", "Wind", Kite::VFXValueType::Vec3, Kite::VFXTypedValue::FromVec3({0.0f, 0.0f, 0.0f}), false, 0.0f, 1.0f, ""},
        {"OldParam", "Old", Kite::VFXValueType::Float, Kite::VFXTypedValue::FromFloat(1.0f), false, 0.0f, 10.0f, ""}
    };
    def.ParameterBindings = {
        {"RateParam", emId, Kite::VFXBindableTarget::EmissionRate},
        {"TintParam", emId, Kite::VFXBindableTarget::StartColor},
        {"LitParam", emId, Kite::VFXBindableTarget::LightingEnabled},
        {"BurstParam", emId, Kite::VFXBindableTarget::BurstCount},
        {"WindParam", emId, Kite::VFXBindableTarget::Wind}
    };

    uint64_t uuid = 0;
    VFX_TEST_CHECK(Kite::VFXAssetCodec::SaveToFile(assetPath, def, &uuid) && uuid != 0, "Save Blackboard .kiteasset");

    Kite::VFXResourceCache localCache;
    auto scene = std::make_shared<Kite::Scene>();
    scene->GetVFXSystem().SetResourceCache(&localCache);

    auto entA = scene->CreateEntity("InstanceA");
    auto& compA = entA.AddComponent<Kite::VFXComponent>();
    compA.SetReference(Kite::UUID(uuid), assetPath);

    auto entB = scene->CreateEntity("InstanceB");
    auto& compB = entB.AddComponent<Kite::VFXComponent>();
    compB.SetReference(Kite::UUID(uuid), assetPath);

    const auto hA = scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(entA));
    const auto hB = scene->GetVFXSystem().EnsureInstance(*scene, static_cast<entt::entity>(entB));
    const auto* instA = scene->GetVFXSystem().GetInstance(hA);
    const auto* instB = scene->GetVFXSystem().GetInstance(hB);
    VFX_TEST_CHECK(instA && instB && instA->SharedRecord.get() == instB->SharedRecord.get(),
                   "Both instances share one flyweight VFXAssetRecord");

    // Apply divergent overrides cleanly without mutating SharedRecord->Definition
    scene->GetVFXSystem().SetParameterOverride(*scene, static_cast<entt::entity>(entA),
                                               "RateParam", Kite::VFXTypedValue::FromFloat(120.0f));
    scene->GetVFXSystem().SetParameterOverride(*scene, static_cast<entt::entity>(entA),
                                               "TintParam", Kite::VFXTypedValue::FromColor({0.1f, 0.2f, 0.9f, 1.0f}));
    scene->GetVFXSystem().SetParameterOverride(*scene, static_cast<entt::entity>(entA),
                                               "LitParam", Kite::VFXTypedValue::FromBool(true));
    scene->GetVFXSystem().SetParameterOverride(*scene, static_cast<entt::entity>(entA),
                                               "BurstParam", Kite::VFXTypedValue::FromInt(24));
    scene->GetVFXSystem().SetParameterOverride(*scene, static_cast<entt::entity>(entA),
                                               "WindParam", Kite::VFXTypedValue::FromVec3({3.0f, 0.5f, 0.0f}));
    scene->GetVFXSystem().SetParameterOverride(*scene, static_cast<entt::entity>(entA),
                                               "OldParam", Kite::VFXTypedValue::FromFloat(4.0f));
    scene->GetVFXSystem().SetParameterOverride(*scene, static_cast<entt::entity>(entB),
                                               "RateParam", Kite::VFXTypedValue::FromFloat(45.0f));

    VFX_TEST_CHECK(instA->EffectiveDefinition.Emitters[0].Config.EmissionRate == 120.0f &&
                   instA->EffectiveDefinition.Emitters[0].Config.LightingEnabled == true &&
                   instA->EffectiveDefinition.Emitters[0].Config.BurstCount == 24u &&
                   instA->EffectiveDefinition.Emitters[0].Config.Wind.x == 3.0f &&
                   instA->EffectiveDefinition.Emitters[0].Config.StartColor.b == 0.9f,
                   "Entity A overrides propagate cleanly into effective emitter config");
    VFX_TEST_CHECK(instB->EffectiveDefinition.Emitters[0].Config.EmissionRate == 45.0f &&
                   instB->EffectiveDefinition.Emitters[0].Config.LightingEnabled == false,
                   "Entity B stays isolated from Entity A overrides");
    VFX_TEST_CHECK(instA->SharedRecord->Definition.Emitters[0].Config.EmissionRate == 10.0f,
                   "Immutable SharedRecord remains untouched");

    // Resetting B restores B default without disturbing A
    scene->GetVFXSystem().ResetParameterOverride(*scene, static_cast<entt::entity>(entB), "RateParam");
    VFX_TEST_CHECK(instB->EffectiveDefinition.Emitters[0].Config.EmissionRate == 10.0f &&
                   instA->EffectiveDefinition.Emitters[0].Config.EmissionRate == 120.0f,
                   "ResetParameterOverride restores authored default cleanly");

    // Scene round-trip preserves overrides
    const std::string savedScene = Kite::SceneSerializer(scene.get()).SerializeToString();
    auto reopened = std::make_shared<Kite::Scene>();
    reopened->GetVFXSystem().SetResourceCache(&localCache);
    VFX_TEST_CHECK(Kite::SceneSerializer(reopened.get()).DeserializeFromString(savedScene), "Deserialize override scene");
    Kite::Entity reopenedA{};
    for (auto eId : reopened->GetRegistry().view<Kite::TagComponent>()) {
        if (reopened->GetRegistry().get<Kite::TagComponent>(eId).Tag == "InstanceA") {
            reopenedA = Kite::Entity{eId, reopened.get()};
            break;
        }
    }
    VFX_TEST_CHECK(reopenedA, "Reopened InstanceA exists");
    const auto hReA = reopened->GetVFXSystem().EnsureInstance(*reopened, static_cast<entt::entity>(reopenedA));
    const auto* instReA = reopened->GetVFXSystem().GetInstance(hReA);
    VFX_TEST_CHECK(instReA && instReA->EffectiveDefinition.Emitters[0].Config.EmissionRate == 120.0f,
                   "Reopened scene preserves parameter overrides");

    // Live reload revision: compatible RateParam retained, TintParam changed Color->Float -> type mismatch fallback, OldParam removed -> diagnostic
    def.ExposedParameters = {
        {"RateParam", "Rate", Kite::VFXValueType::Float, Kite::VFXTypedValue::FromFloat(25.0f), true, 0.0f, 500.0f, ""},
        {"TintParam", "TintScalar", Kite::VFXValueType::Float, Kite::VFXTypedValue::FromFloat(0.75f), false, 0.0f, 1.0f, ""},
        {"LitParam", "Lit", Kite::VFXValueType::Bool, Kite::VFXTypedValue::FromBool(false), false, 0.0f, 1.0f, ""},
        {"BurstParam", "Burst", Kite::VFXValueType::Int, Kite::VFXTypedValue::FromInt(5), false, 0.0f, 1.0f, ""},
        {"WindParam", "Wind", Kite::VFXValueType::Vec3, Kite::VFXTypedValue::FromVec3({0.0f, 0.0f, 0.0f}), false, 0.0f, 1.0f, ""}
    };
    def.ParameterBindings = {
        {"RateParam", emId, Kite::VFXBindableTarget::EmissionRate},
        {"LitParam", emId, Kite::VFXBindableTarget::LightingEnabled},
        {"BurstParam", emId, Kite::VFXBindableTarget::BurstCount},
        {"WindParam", emId, Kite::VFXBindableTarget::Wind}
    };
    uint64_t uuidAfter = 0;
    VFX_TEST_CHECK(Kite::VFXAssetCodec::SaveToFile(assetPath, def, &uuidAfter) && uuidAfter == uuid,
                   "Save incompatible-revision .kiteasset");

    std::vector<Kite::VFXDiagnostic> reloadDiags;
    VFX_TEST_CHECK(reopened->GetVFXSystem().ReloadAsset(*reopened, Kite::UUID(uuid), assetPath, &reloadDiags),
                   "ReloadAsset succeeds against new valid revision");
    const auto* instReloaded = reopened->GetVFXSystem().GetEntityInstance(*reopened, static_cast<entt::entity>(reopenedA));
    VFX_TEST_CHECK(instReloaded && instReloaded->EffectiveDefinition.Emitters[0].Config.EmissionRate == 120.0f,
                   "Compatible RateParam override retained after reload");
    Kite::VFXTypedValue tintAfter{};
    VFX_TEST_CHECK(instReloaded->ResolvedBlackboard.GetValue("TintParam", tintAfter) &&
                   tintAfter.Type == Kite::VFXValueType::Float &&
                   std::abs(tintAfter.VecVal.x - 0.75f) < 1e-4f,
                   "Type-mismatched TintParam falls back cleanly to new revision default");
    bool hasTypeMismatch = false;
    bool hasRemovedDiag = false;
    for (const auto& d : reloadDiags) {
        if (d.Code == "OVERRIDE_TYPE_MISMATCH" && d.PropertyPath == "TintParam") hasTypeMismatch = true;
        if (d.Code == "OVERRIDE_PARAM_REMOVED" && d.PropertyPath == "OldParam") hasRemovedDiag = true;
    }
    VFX_TEST_CHECK(hasTypeMismatch && hasRemovedDiag,
                   "ReloadAsset emits OVERRIDE_TYPE_MISMATCH and OVERRIDE_PARAM_REMOVED diagnostics");
    return true;
}

bool RunVFXPersistenceUnitTests() {
    std::cout << "  - Running TestContentBrowserCreatesVFXAsset ...\n";
    VFX_TEST_CHECK(TestContentBrowserCreatesVFXAsset(), "TestContentBrowserCreatesVFXAsset failed");
    VFX_TEST_CHECK(TestDisabledModuleStateIsAuthored(), "Disabled module persistence");
    VFX_TEST_CHECK(TestLegacyCodecRetainsCompleteCurves(), "Legacy module codec regression");
    VFX_TEST_CHECK(TestSharedReferenceVersusUniqueStorage(), "Shared/unique storage regression");
    VFX_TEST_CHECK(TestProductionEffectAdapters(), "Production adapters failed");
    VFX_TEST_CHECK(TestAssemblyAndPrefabVFXRoundTrip(), "Assembly and PrefabInstance VFX round-trip failed");
    VFX_TEST_CHECK(TestRelocateVFXSceneAndCacheFlyweightIsolation(), "Relocate and flyweight isolation failed");
    VFX_TEST_CHECK(TestMountedPakVFXReferenceAndMissingAssetFailure(), "Mounted pak VFX / missing error failed");
    VFX_TEST_CHECK(TestBlackboardInstanceOverridesAndLiveReload(), "Blackboard overrides and live reload failed");
    std::cout << "  - Running TestBaselineEmitterSerializer ...\n";
    VFX_TEST_CHECK(TestBaselineEmitterSerializer(), "TestBaselineEmitterSerializer failed");
    std::cout << "  - Running TestVFXEffectRoundTrip ...\n";
    VFX_TEST_CHECK(TestVFXEffectRoundTrip(), "TestVFXEffectRoundTrip failed");
    std::cout << "  - Running TestLegacyV1Migration ...\n";
    VFX_TEST_CHECK(TestLegacyV1Migration(), "TestLegacyV1Migration failed");
    std::cout << "  - Running TestTransactionalSaveAndErrorPreservation ...\n";
    VFX_TEST_CHECK(TestTransactionalSaveAndErrorPreservation(), "TestTransactionalSaveAndErrorPreservation failed");
    std::cout << "  - Running TestSceneVFXRoundTrip ...\n";
    VFX_TEST_CHECK(TestSceneVFXRoundTrip(), "TestSceneVFXRoundTrip failed");
    std::cout << "  - Running TestReferenceVFXAssetsRoundTrip ...\n";
    VFX_TEST_CHECK(TestReferenceVFXAssetsRoundTrip(), "TestReferenceVFXAssetsRoundTrip failed");
    return true;
}
