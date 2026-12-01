#include "RenderTestCommon.hpp"
#include <Kite/RenderWorld.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/SceneExtraction.hpp>
#include <fstream>
#include <sstream>
#include <Kite/Scene.hpp>
#include <Kite/Components.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/SceneLighting.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/PrefabSerializer.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/FileSystem.hpp>
#include <chrono>

namespace Kite::RenderTests {

    static bool Test_RenderWorldEmptyScene() {
        Scene scene;
        RenderWorld world = ExtractRenderWorld(scene);
        RENDER_CHECK(world.IsEmpty(), "Empty scene extracts empty RenderWorld");
        RENDER_CHECK(world.GetMeshCount() == 0, "No meshes in empty scene");
        RENDER_CHECK(world.GetPointLightCount() == 0, "No point lights in empty scene");
        RENDER_CHECK(world.GetSpotLightCount() == 0, "No spot lights in empty scene");
        RENDER_CHECK(!world.DirectionalLight.has_value(), "No directional light in empty scene");
        return true;
    }

    static bool Test_RenderWorldMeshAndMaterialExtraction() {
        Scene scene;
        Entity e1 = scene.CreateEntity("CubeEntity");
        auto& tc1 = e1.GetComponent<TransformComponent>();
        tc1.Translation = glm::vec3(2.0f, 3.0f, 4.0f);
        tc1.Scale = glm::vec3(1.5f);

        auto& mc1 = e1.AddComponent<MeshInstance3D>();
        mc1.AssetPath = "builtin://cube";
        mc1.Color1 = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
        mc1.Color2 = glm::vec4(0.0f, 1.0f, 0.0f, 1.0f);
        mc1.TileScale = 2.0f;
        mc1.PatternMode = 2;

        std::unordered_set<uint32_t> selected{ static_cast<uint32_t>(e1) };
        SceneExtractionOptions options;
        options.SelectedEntities = &selected;

        RenderWorld world = ExtractRenderWorld(scene, options);
        RENDER_CHECK(!world.IsEmpty(), "Extracted world is not empty");
        RENDER_CHECK(world.GetMeshCount() == 1, "Exactly one mesh instance extracted");

        const auto& meshInst = world.Meshes[0];
        RENDER_CHECK(meshInst.EntityID == static_cast<uint32_t>(e1), "EntityID matches");
        RENDER_CHECK(meshInst.StableUUID == e1.GetUUID(), "StableUUID matches IDComponent");
        RENDER_CHECK(meshInst.MeshURI == "builtin://cube", "MeshURI matches");
        RENDER_CHECK(meshInst.BuiltinId.has_value() && meshInst.BuiltinId.value() == BuiltinMeshId::Cube, "BuiltinId parsed correctly");
        RENDER_CHECK(meshInst.Selected, "Entity correctly marked as selected");
        RENDER_CHECK(meshInst.Material.AlbedoColor == mc1.Color1, "Color1 matches");
        RENDER_CHECK(meshInst.Material.SecondaryColor == mc1.Color2, "Color2 matches");
        RENDER_CHECK(meshInst.Material.TileScale == glm::vec2(2.0f), "TileScale matches");
        RENDER_CHECK(meshInst.Material.PatternMode == 2, "PatternMode matches");

        // Verify world transform translation matches
        glm::vec3 worldPos = glm::vec3(meshInst.WorldTransform[3]);
        RENDER_CHECK(glm::distance(worldPos, glm::vec3(2.0f, 3.0f, 4.0f)) < 0.001f, "Extracted world transform translation matches");

        // Verify entity to stable UUID lookup
        auto stableUUID = world.FindStableUUID(static_cast<uint32_t>(e1));
        RENDER_CHECK(stableUUID.has_value() && stableUUID.value() == e1.GetUUID(), "FindStableUUID correctly returns entity UUID");

        return true;
    }

    static bool Test_RenderWorldNestedTransforms() {
        Scene scene;
        Entity parent = scene.CreateEntity("Parent");
        auto& ptc = parent.GetComponent<TransformComponent>();
        ptc.Translation = glm::vec3(10.0f, 0.0f, 0.0f);

        Entity child = scene.CreateEntity("Child");
        auto& ctc = child.GetComponent<TransformComponent>();
        ctc.Translation = glm::vec3(0.0f, 5.0f, 0.0f);
        auto& cmc = child.AddComponent<MeshInstance3D>();
        cmc.AssetPath = "builtin://sphere";

        scene.SetParent(child, parent, false); // Child local offset is relative to parent

        RenderWorld world = ExtractRenderWorld(scene);
        RENDER_CHECK(world.GetMeshCount() == 1, "One mesh extracted from child");

        glm::vec3 childWorldPos = glm::vec3(world.Meshes[0].WorldTransform[3]);
        RENDER_CHECK(glm::distance(childWorldPos, glm::vec3(10.0f, 5.0f, 0.0f)) < 0.001f, "Parent transform propagated correctly to child mesh");

        return true;
    }

    static bool Test_RenderWorldLightsAndSkyboxExtraction() {
        Scene scene;
        // Directional Light
        Entity sun = scene.CreateEntity("Sun");
        auto& dlc = sun.AddComponent<DirectionalLightComponent>();
        dlc.Color = glm::vec3(1.0f, 0.95f, 0.9f);
        dlc.Intensity = 2.5f;

        // Point Light
        Entity lamp = scene.CreateEntity("Lamp");
        auto& ltc = lamp.GetComponent<TransformComponent>();
        ltc.Translation = glm::vec3(1.0f, 2.0f, 3.0f);
        auto& plc = lamp.AddComponent<PointLightComponent>();
        plc.Color = glm::vec3(0.0f, 1.0f, 1.0f);
        plc.Radius = 15.0f;
        plc.Shadows.CastShadows=false;plc.Shadows.Bias=.004f;

        // Spot Light
        Entity spot = scene.CreateEntity("Spot");
        auto& stc = spot.GetComponent<TransformComponent>();
        stc.Translation = glm::vec3(5.0f, 10.0f, 5.0f);
        auto& slc = spot.AddComponent<SpotLightComponent>();
        slc.Intensity = 12.0f;
        slc.Range = 40.0f;
        slc.Shadows.NearPlane=.15f;slc.Shadows.FilterRadius=2;

        // Area Light (LTC Disk / Rect)
        Entity rectEntity = scene.CreateEntity("AreaDisk");
        auto& rtc = rectEntity.GetComponent<TransformComponent>();
        rtc.Translation = glm::vec3(-2.0f, 4.0f, 1.0f);
        auto& rlc = rectEntity.AddComponent<RectLightComponent>();
        rlc.Shape = AreaLightShape::Disk;
        rlc.Color = glm::vec3(0.9f, 0.7f, 0.5f);
        rlc.Intensity = 25.0f;
        rlc.Width = 3.5f;
        rlc.Height = 1.8f;
        rlc.Range = 22.0f;
        rlc.TwoSided = true;

        // Planar Reflector
        Entity planarEntity = scene.CreateEntity("FloorMirror");
        auto& prtc = planarEntity.GetComponent<TransformComponent>();
        prtc.Translation = glm::vec3(0.0f, 1.25f, -3.0f);
        auto& prc = planarEntity.AddComponent<PlanarReflectionComponent>();
        prc.HalfExtents = glm::vec2(6.5f, 4.25f);
        prc.ResolutionScale = 0.75f;
        prc.ClipPlaneOffset = 0.02f;
        prc.EdgeFadeDistance = 0.35f;
        prc.MaxRoughness = 0.6f;
        prc.Intensity = 0.9f;
        prc.CaptureShadows = false;
        prc.ClipToExtents = false;
        prc.CaptureMode = PlanarReflectionCaptureMode::Manual;

        // Skybox
        Entity sky = scene.CreateEntity("Sky");
        auto& sc = sky.AddComponent<SkyboxComponent>();
        sc.Type = SkyboxType::HDRCubemap;
        sc.EnvironmentLighting = true;
        sc.HDRPath = "assets/textures/sky.hdr";
        sc.Intensity = 1.8f;

        RenderWorld world = ExtractRenderWorld(scene);
        RENDER_CHECK(world.DirectionalLight.has_value(), "Directional light extracted");
        RENDER_CHECK(world.DirectionalLight->Intensity == 2.5f, "Directional light intensity matches");
        RENDER_CHECK(world.DirectionalLight->Color == dlc.Color, "Directional light color matches");

        RENDER_CHECK(world.GetPointLightCount() == 1, "Point light extracted");
        RENDER_CHECK(glm::distance(world.PointLights[0].Position, glm::vec3(1.0f, 2.0f, 3.0f)) < 0.001f, "Point light position matches world transform");
        RENDER_CHECK(world.PointLights[0].Radius == 15.0f, "Point light radius matches");

        RENDER_CHECK(world.GetSpotLightCount() == 1, "Spot light extracted");
        RENDER_CHECK(glm::distance(world.SpotLights[0].Position, glm::vec3(5.0f, 10.0f, 5.0f)) < 0.001f, "Spot light position matches world transform");
        RENDER_CHECK(world.SpotLights[0].Range == 40.0f, "Spot light range matches");
        RENDER_CHECK(world.RectLights.size() == 1 &&
                     world.RectLights[0].Shape == AreaLightShape::Disk &&
                     Near(world.RectLights[0].Width, 3.5f) &&
                     Near(world.RectLights[0].Height, 1.8f) &&
                     Near(world.RectLights[0].Range, 22.0f) &&
                     world.RectLights[0].TwoSided &&
                     world.RectLights[0].ShadowPolicy == AreaLightShadowPolicy::UnshadowedAnalyticLTC,
            "M15-U5-44.1 / 44.2: RectLightComponent extracts Shape, dimensions, range, sidedness, and shadow policy");
        RENDER_CHECK(world.PlanarReflectors.size() == 1 &&
                     glm::distance(world.PlanarReflectors[0].Position, glm::vec3(0.0f, 1.25f, -3.0f)) < 1e-4f &&
                     Near(world.PlanarReflectors[0].HalfExtents.x, 6.5f) &&
                     Near(world.PlanarReflectors[0].HalfExtents.y, 4.25f) &&
                     Near(world.PlanarReflectors[0].ResolutionScale, 0.75f) &&
                     Near(world.PlanarReflectors[0].ClipPlaneOffset, 0.02f) &&
                     Near(world.PlanarReflectors[0].MaxRoughness, 0.6f) &&
                     !world.PlanarReflectors[0].CaptureShadows &&
                     !world.PlanarReflectors[0].ClipToExtents &&
                     world.PlanarReflectors[0].CaptureMode == PlanarReflectionCaptureMode::Manual,
            "M15-U5-46.1: PlanarReflectionComponent extracts plane basis, extents, resolution scale and policy flags");
        RENDER_CHECK(!world.PointLights[0].Shadows.CastShadows&&world.PointLights[0].Shadows.Bias==.004f,"Point shadow controls extracted");
        RENDER_CHECK(world.SpotLights[0].Shadows.NearPlane==.15f&&world.SpotLights[0].Shadows.FilterRadius==2,"Spot shadow controls extracted");
        const std::string savedSceneText = SceneSerializer(&scene).SerializeToString();
        Scene reopened;RENDER_CHECK(SceneSerializer(&reopened).DeserializeFromString(savedSceneText),"Local light shadow & area-light controls reopen");
        const auto restored=ExtractRenderWorld(reopened);
        RENDER_CHECK(!restored.PointLights[0].Shadows.CastShadows&&restored.PointLights[0].Shadows.Bias==.004f&&restored.SpotLights[0].Shadows.NearPlane==.15f&&restored.SpotLights[0].Shadows.FilterRadius==2,"Local light shadow controls survive scene persistence");
        RENDER_CHECK(restored.RectLights.size() == 1 && restored.RectLights[0].Shape == AreaLightShape::Disk &&
                     Near(restored.RectLights[0].Width, 3.5f) && restored.RectLights[0].TwoSided,
            "M15-U5-44.3: RectLightComponent Shape=Disk and parameters survive scene round-trip");
        RENDER_CHECK(restored.PlanarReflectors.size() == 1 &&
                     Near(restored.PlanarReflectors[0].HalfExtents.x, 6.5f) &&
                     Near(restored.PlanarReflectors[0].ResolutionScale, 0.75f) &&
                     !restored.PlanarReflectors[0].CaptureShadows &&
                     restored.PlanarReflectors[0].CaptureMode == PlanarReflectionCaptureMode::Manual,
            "M15-U5-46.1: PlanarReflectionComponent survives SceneSerializer round-trip");

        // RuntimeComponentCodec duplicate/copy round-trip
        RegisterRuntimeComponentCodecs();
        auto clonedMirror = scene.CreateEntity("ClonedMirror");
        std::unordered_map<UUID, entt::entity> uuidMap;
        ComponentCopyContext copyCtx{
            scene.GetRegistry(),
            static_cast<entt::entity>(clonedMirror),
            scene.GetRegistry(),
            static_cast<entt::entity>(planarEntity),
            uuidMap
        };
        ComponentCodecRegistry::Get().CopyAllComponents(copyCtx);
        RENDER_CHECK(clonedMirror.HasComponent<PlanarReflectionComponent>() &&
                     Near(clonedMirror.GetComponent<PlanarReflectionComponent>().ResolutionScale, 0.75f) &&
                     clonedMirror.GetComponent<PlanarReflectionComponent>().CaptureMode == PlanarReflectionCaptureMode::Manual,
            "M15-U5-46.1: RuntimeComponentCodec clones PlanarReflectionComponent fields");

        // Legacy scene without Shape: must default safely to Rectangle
        std::string legacyRectYaml = savedSceneText;
        const auto shapePos = legacyRectYaml.find("      Shape: Disk\n");
        RENDER_CHECK(shapePos != std::string::npos, "SceneSerializer writes explicit Shape field for RectLightComponent");
        legacyRectYaml.erase(shapePos, std::string("      Shape: Disk\n").size());
        Scene legacyRectScene;
        RENDER_CHECK(SceneSerializer(&legacyRectScene).DeserializeFromString(legacyRectYaml),
            "M15-U5-44.3: Legacy RectLight YAML without Shape field loads cleanly");
        const auto legacyRestored = ExtractRenderWorld(legacyRectScene);
        RENDER_CHECK(legacyRestored.RectLights.size() == 1 && legacyRestored.RectLights[0].Shape == AreaLightShape::Rectangle,
            "M15-U5-44.3: Omitted RectLight Shape defaults to Rectangle");

        const auto assemblyPath=std::filesystem::temp_directory_path()/
            ("kite-local-light-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+".kiteasset");
        struct Cleanup {std::filesystem::path Path;~Cleanup(){std::error_code error;std::filesystem::remove(Path,error);}}cleanup{assemblyPath};
        // Exercise both entity export/import and Assembly Editor data save/load.
        auto verifyShadows=[](const LocalShadowSettings& a,const LocalShadowSettings& b){return
            a.CastShadows==b.CastShadows&&Near(a.Bias,b.Bias)&&Near(a.SlopeBias,b.SlopeBias)&&
            Near(a.NormalBias,b.NormalBias)&&Near(a.FilterRadius,b.FilterRadius)&&Near(a.NearPlane,b.NearPlane);};
        auto& assemblySpot=lamp.AddComponent<SpotLightComponent>();
        auto& assemblyRect=lamp.AddComponent<RectLightComponent>();
        auto& assemblyPlanar=lamp.AddComponent<PlanarReflectionComponent>();
        assemblyPlanar.HalfExtents={7.25f,3.5f}; assemblyPlanar.ResolutionScale=0.8f;
        assemblyPlanar.MaxRoughness=0.55f; assemblyPlanar.CaptureMode=PlanarReflectionCaptureMode::Manual;
        assemblyRect.Shape=AreaLightShape::Disk; assemblyRect.Width=2.75f; assemblyRect.Height=1.25f;
        assemblyRect.Range=18.5f; assemblyRect.TwoSided=true; assemblyRect.Intensity=14.0f;
        plc.Shadows={false,.012f,.023f,.034f,1.25f,.15f};
        assemblySpot.Shadows={true,.045f,.056f,.067f,.75f,.2f};
        RENDER_CHECK(PrefabSerializer::Serialize(assemblyPath,lamp),"Export local-light prefab");
        Scene assemblyScene;auto imported=PrefabSerializer::Deserialize(assemblyPath,&assemblyScene);
        RENDER_CHECK(imported&&verifyShadows(imported.GetComponent<PointLightComponent>().Shadows,plc.Shadows)&&
            verifyShadows(imported.GetComponent<SpotLightComponent>().Shadows,assemblySpot.Shadows)&&
            imported.HasComponent<RectLightComponent>()&&
            imported.GetComponent<RectLightComponent>().Shape==AreaLightShape::Disk&&
            Near(imported.GetComponent<RectLightComponent>().Width,2.75f)&&
            imported.GetComponent<RectLightComponent>().TwoSided&&
            imported.HasComponent<PlanarReflectionComponent>()&&
            Near(imported.GetComponent<PlanarReflectionComponent>().HalfExtents.x,7.25f)&&
            Near(imported.GetComponent<PlanarReflectionComponent>().ResolutionScale,0.8f)&&
            imported.GetComponent<PlanarReflectionComponent>().CaptureMode==PlanarReflectionCaptureMode::Manual,"Entity prefab round-trip keeps local-shadow, area-light and planar reflection fields");
        auto assembly=PrefabSerializer::LoadPrefabDocument(assemblyPath);
        const auto* prScale = assembly.RootNode.FindProperty("PlanarReflectionComponent", "ResolutionScale");
        const auto* rectShape = assembly.RootNode.FindProperty("RectLightComponent", "Shape");
        const auto* plBias = assembly.RootNode.FindProperty("PointLightComponent", "Shadows.Bias");
        const auto* spBias = assembly.RootNode.FindProperty("SpotLightComponent", "Shadows.Bias");
        RENDER_CHECK(assembly.IsValid&&assembly.RootNode.HasComponent("PointLightComponent")&&
            assembly.RootNode.HasComponent("SpotLightComponent")&&assembly.RootNode.HasComponent("RectLightComponent")&&
            assembly.RootNode.HasComponent("PlanarReflectionComponent")&&
            prScale&&Near(prScale->AsFloat(),0.8f)&&
            rectShape&&rectShape->AsString()=="Disk"&&
            plBias&&Near(plBias->AsFloat(),plc.Shadows.Bias)&&spBias&&Near(spBias->AsFloat(),assemblySpot.Shadows.Bias),
            "Prefab Document keeps local lights, shadows, area light and planar reflection");
        RENDER_CHECK(PrefabSerializer::SavePrefabDocument(assemblyPath,assembly),"Save local-light prefab document");
        const auto savedAssembly=PrefabSerializer::LoadPrefabDocument(assemblyPath);
        const auto* prMaxR = savedAssembly.RootNode.FindProperty("PlanarReflectionComponent", "MaxRoughness");
        const auto* rectShape2 = savedAssembly.RootNode.FindProperty("RectLightComponent", "Shape");
        const auto* rectH = savedAssembly.RootNode.FindProperty("RectLightComponent", "Height");
        const auto* plBias2 = savedAssembly.RootNode.FindProperty("PointLightComponent", "Shadows.Bias");
        const auto* spBias2 = savedAssembly.RootNode.FindProperty("SpotLightComponent", "Shadows.Bias");
        RENDER_CHECK(savedAssembly.IsValid&&savedAssembly.RootNode.HasComponent("PointLightComponent")&&
            savedAssembly.RootNode.HasComponent("SpotLightComponent")&&savedAssembly.RootNode.HasComponent("RectLightComponent")&&
            savedAssembly.RootNode.HasComponent("PlanarReflectionComponent")&&
            prMaxR&&Near(prMaxR->AsFloat(),0.55f)&&
            rectShape2&&rectShape2->AsString()=="Disk"&&
            rectH&&Near(rectH->AsFloat(),1.25f)&&
            plBias2&&Near(plBias2->AsFloat(),plc.Shadows.Bias)&&spBias2&&Near(spBias2->AsFloat(),assemblySpot.Shadows.Bias),
            "Prefab save preserves shadow, area-light and planar reflection fields");
        const auto validAssembly=FileSystem::ReadTextFile(assemblyPath);
        for(const auto* invalid:{"invalid","1e9999"}) {
            auto corruptPrefab=[&](std::string text){
                const auto marker = text.find("path: \"Shadows.Bias\"");
                const auto valStart = text.find("value:", marker);
                text.replace(valStart, text.find('\n', valStart) - valStart, std::string("value: ") + invalid);
                return text;
            };
            auto corruptScene=[&](std::string text){const auto start=text.find("ShadowBias:");
                text.replace(start,text.find('\n',start)-start,std::string("ShadowBias: ")+invalid);return text;};
            RENDER_CHECK(FileSystem::WriteTextFileAtomically(assemblyPath,corruptPrefab(validAssembly)),"Stage malformed shadow value");
            auto malformed=PrefabSerializer::LoadPrefabDocument(assemblyPath);
            const auto* biasProp = malformed.RootNode.FindProperty("PointLightComponent", "Shadows.Bias");
            RENDER_CHECK(malformed.IsValid&&(!biasProp||Near(biasProp->AsFloat(LocalShadowSettings{}.Bias),LocalShadowSettings{}.Bias)),"Malformed prefab shadow float keeps default without throwing");
            Scene malformedScene;auto malformedEntity=PrefabSerializer::Deserialize(assemblyPath,&malformedScene);
            RENDER_CHECK(malformedEntity&&Near(malformedEntity.GetComponent<PointLightComponent>().Shadows.Bias,LocalShadowSettings{}.Bias),"Malformed prefab entity shadow value is safe");
            Scene malformedSceneText;
            RENDER_CHECK(SceneSerializer(&malformedSceneText).DeserializeFromString(corruptScene(SceneSerializer(&scene).SerializeToString())),"Malformed scene shadow float is safe");
        }

        RENDER_CHECK(world.Skybox.Enabled, "Skybox enabled");
        RENDER_CHECK(world.Skybox.EnvironmentLighting, "Skybox environment lighting opt-in extracted");
        RENDER_CHECK(world.Skybox.Type == static_cast<int>(SkyboxType::HDRCubemap), "Skybox type matches");
        RENDER_CHECK(world.Skybox.HDRPath == "assets/textures/sky.hdr", "Skybox HDR path matches");
        RENDER_CHECK(world.Skybox.Intensity == 1.8f, "Skybox intensity matches");

        return true;
    }

    static bool Test_SkyBackgroundDoesNotImplyLighting() {
        RenderWorld world;
        world.Skybox.Authored = true;
        world.Skybox.Enabled = true;
        world.Skybox.EnvironmentLighting = false;
        const auto lighting = ResolveSceneLighting(world);
        RENDER_CHECK(lighting.Environment, "Sky background remains visible when authored");
        RENDER_CHECK(!lighting.EnvironmentLighting, "Sky background does not opt into environment lighting");
        RENDER_CHECK(lighting.AmbientIntensity == 0.0f, "Sky background does not illuminate receivers by default");
        RenderWorld fill;fill.DirectionalLight=RenderDirectionalLight{};
        const auto withoutSky=ResolveSceneLighting(fill);
        fill.Skybox=world.Skybox;fill.Skybox.ZenithColor=fill.Skybox.HorizonColor=fill.Skybox.GroundColor={1,0,0,1};
        const auto withBackground=ResolveSceneLighting(fill);
        RENDER_CHECK(withBackground.AmbientColor==withoutSky.AmbientColor&&withBackground.AmbientIntensity==withoutSky.AmbientIntensity,
                     "Background-only sky does not retint an existing authored directional fill");

        world.Skybox.EnvironmentLighting = true;
        const auto enabled = ResolveSceneLighting(world);
        RENDER_CHECK(enabled.EnvironmentLighting && enabled.AmbientIntensity > 0.0f,
                     "Explicit sky environment lighting contributes ambient energy");
        Scene source;auto sky=source.CreateEntity("Authored sky");
        auto& component=sky.AddComponent<SkyboxComponent>();
        RENDER_CHECK(!component.EnvironmentLighting,"A newly authored atmosphere is background-only");
        component.EnvironmentLighting=true;
        const auto text=SceneSerializer(&source).SerializeToString();
        Scene reopened;RENDER_CHECK(SceneSerializer(&reopened).DeserializeFromString(text),"Environment opt-in scene reopens");
        RENDER_CHECK(ExtractRenderWorld(reopened).Skybox.EnvironmentLighting,"Environment opt-in survives serialization");
        auto omitted=text;const auto field=omitted.find("      EnvironmentLighting: true\n");
        RENDER_CHECK(field!=std::string::npos,"Saved scene explicitly records lighting ownership");
        omitted.erase(field,std::string("      EnvironmentLighting: true\n").size());
        Scene absent;RENDER_CHECK(SceneSerializer(&absent).DeserializeFromString(omitted),"Scene without opt-in field reopens");
        RENDER_CHECK(!ExtractRenderWorld(absent).Skybox.EnvironmentLighting,"Absent lighting opt-in remains disabled");
        return true;
    }

    static bool Test_RenderWorldImmutabilityAndIsolation() {
        Scene scene;
        Entity e1 = scene.CreateEntity("ObjectA");
        e1.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
        Entity e2 = scene.CreateEntity("ObjectB");
        e2.AddComponent<MeshInstance3D>().AssetPath = "builtin://sphere";

        // Snapshot
        RenderWorld snapshot = ExtractRenderWorld(scene);
        RENDER_CHECK(snapshot.GetMeshCount() == 2, "Snapshot has 2 meshes");

        // Mutate scene after extraction: delete e1, change e2 transform
        scene.DestroyEntity(e1);
        auto& tc2 = e2.GetComponent<TransformComponent>();
        tc2.Translation = glm::vec3(100.0f, 0.0f, 0.0f);
        scene.UpdateWorldTransforms();

        // Verify snapshot remains completely unaffected
        RENDER_CHECK(snapshot.GetMeshCount() == 2, "Snapshot mesh count unaffected by subsequent entity deletion");
        const RenderMeshInstance* snap1 = nullptr;
        const RenderMeshInstance* snap2 = nullptr;
        for (const auto& m : snapshot.Meshes) {
            if (m.EntityID == static_cast<uint32_t>(e1)) snap1 = &m;
            if (m.EntityID == static_cast<uint32_t>(e2)) snap2 = &m;
        }
        RENDER_CHECK(snap1 != nullptr && snap1->MeshURI == "builtin://cube", "First mesh unchanged in snapshot");
        RENDER_CHECK(snap2 != nullptr && snap2->MeshURI == "builtin://sphere", "Second mesh unchanged in snapshot");
        RENDER_CHECK(snap2 != nullptr && glm::distance(glm::vec3(snap2->WorldTransform[3]), glm::vec3(0.0f)) < 0.001f,
            "Snapshot transform unaffected by subsequent scene mutation");

        // Re-extracting scene now reflects the new state
        RenderWorld newWorld = ExtractRenderWorld(scene);
        RENDER_CHECK(newWorld.GetMeshCount() == 1, "New world reflects deleted entity");
        RENDER_CHECK(newWorld.Meshes[0].EntityID == static_cast<uint32_t>(e2), "Remaining mesh is e2");
        RENDER_CHECK(glm::distance(glm::vec3(newWorld.Meshes[0].WorldTransform[3]), glm::vec3(100.0f, 0.0f, 0.0f)) < 0.001f,
            "New world reflects updated translation");

        return true;
    }

    static bool Test_OwnedSnapshotValues() {
        Scene scene;
        auto entity = scene.CreateEntity("Snapshot owner");
        auto& mesh = entity.AddComponent<MeshInstance3D>(); mesh.AssetPath = "builtin://cube";
        auto& material = entity.AddComponent<MaterialComponent>(); material.AlbedoColor = {1,0,0,1};
        auto& emitter = entity.AddComponent<VFXComponent>();
        const auto beforeRHI = material.RHIMaterialAsset;
        const auto beforeVAO = mesh.VAO;
        auto snapshot = ExtractRenderWorld(static_cast<const Scene&>(scene));
        RENDER_CHECK(material.RHIMaterialAsset == beforeRHI && mesh.VAO == beforeVAO && !mesh.RHIMeshAsset,
            "const extraction never publishes caches or creates GPU resources");
        RENDER_CHECK(snapshot.Meshes.size() == 1 && snapshot.Meshes[0].Material.MaterialAsset && snapshot.Meshes[0].Material.RHIMaterialAsset,
            "snapshot owns CPU material values");
        material.AlbedoColor = {0,1,0,1}; material.SyncToRHI();
        RENDER_CHECK(snapshot.Meshes[0].Material.RHIMaterialAsset->GetDesc().BaseColor.r == 1 &&
            snapshot.Meshes[0].Material.MaterialAsset->GetAlbedoColor().r == 1, "later authoring cannot change snapshot material values");
        return true;
    }

    static bool Test_U11_A3_ExtractionReusesImmutableMaterialSnapshots() {
        Scene scene;
        auto e1 = scene.CreateEntity("StationaryMat1");
        e1.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
        auto& m1 = e1.AddComponent<MaterialComponent>();
        m1.AlbedoColor = {0.8f, 0.2f, 0.1f, 1.0f};
        m1.Roughness = 0.35f;

        auto e2 = scene.CreateEntity("InlineRHIMesh");
        auto& mesh2 = e2.AddComponent<MeshInstance3D>();
        mesh2.AssetPath = "builtin://sphere";
        mesh2.RHIMaterialAsset = std::make_shared<RHI::RHIMaterial>("InlineMeshMat");
        mesh2.RHIMaterialAsset->SetRoughness(0.25f);

        auto e3 = scene.CreateEntity("StationaryMat2SameValues");
        e3.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
        auto& m3 = e3.AddComponent<MaterialComponent>();
        m3.AlbedoColor = {0.8f, 0.2f, 0.1f, 1.0f};
        m3.Roughness = 0.35f;

        const auto snap1 = ExtractRenderWorld(static_cast<const Scene&>(scene));
        const auto snap2 = ExtractRenderWorld(static_cast<const Scene&>(scene));
        RENDER_CHECK(snap1.Meshes.size() == 3 && snap2.Meshes.size() == 3, "All 3 meshes extracted");
        RENDER_CHECK(m1.RHIMaterialAsset == nullptr && m3.RHIMaterialAsset == nullptr,
            "U11-A3: const extraction never mutates ECS MaterialComponent caches");

        auto findByEntity = [](const RenderWorld& w, Entity e) -> const RenderMeshInstance* {
            const uint32_t id = static_cast<uint32_t>(e);
            for (const auto& m : w.Meshes) if (m.EntityID == id) return &m;
            return nullptr;
        };
        const auto* s1e1 = findByEntity(snap1, e1);
        const auto* s2e1 = findByEntity(snap2, e1);
        const auto* s1e2 = findByEntity(snap1, e2);
        const auto* s2e2 = findByEntity(snap2, e2);
        const auto* s1e3 = findByEntity(snap1, e3);
        const auto* s2e3 = findByEntity(snap2, e3);
        RENDER_CHECK(s1e1 && s2e1 && s1e2 && s2e2 && s1e3 && s2e3, "All entities present in both snapshots");
        RENDER_CHECK(s1e1->Material.MaterialAsset.get() == s2e1->Material.MaterialAsset.get() &&
                     s1e1->Material.RHIMaterialAsset.get() == s2e1->Material.RHIMaterialAsset.get(),
            "U11-A3: stationary MaterialComponent reuses exact immutable Material & RHIMaterial handles");
        RENDER_CHECK(s1e2->Material.RHIMaterialAsset.get() == s2e2->Material.RHIMaterialAsset.get(),
            "U11-A3: stationary MeshInstance3D::RHIMaterialAsset reuses exact immutable handle");
        RENDER_CHECK(s1e1->Material.MaterialAsset.get() == s1e3->Material.MaterialAsset.get() &&
                     s1e1->Material.RHIMaterialAsset.get() == s1e3->Material.RHIMaterialAsset.get(),
            "U11-A3: identical material values share immutable handles across entities");

        // Mutate e1 MaterialComponent and e2 inline RHIMaterialAsset; e3 stays stationary.
        m1.AlbedoColor = {0.1f, 0.9f, 0.2f, 1.0f};
        mesh2.RHIMaterialAsset->SetRoughness(0.92f);
        const auto snap3 = ExtractRenderWorld(scene);
        const auto* s3e1 = findByEntity(snap3, e1);
        const auto* s3e2 = findByEntity(snap3, e2);
        const auto* s3e3 = findByEntity(snap3, e3);
        RENDER_CHECK(s3e1 && s3e2 && s3e3, "All entities present after partial edit");
        RENDER_CHECK(s1e1->Material.MaterialAsset->GetAlbedoColor().r > 0.75f &&
                     s3e1->Material.MaterialAsset->GetAlbedoColor().g > 0.85f &&
                     s3e1->Material.MaterialAsset.get() != s1e1->Material.MaterialAsset.get(),
            "U11-A3: editing MaterialComponent preserves earlier snapshot immutability and updates only edited entity");
        RENDER_CHECK(s3e3->Material.MaterialAsset.get() == s1e3->Material.MaterialAsset.get(),
            "U11-A3: unedited entity continues reusing previous immutable handle");
        RENDER_CHECK(s1e2->Material.RHIMaterialAsset->GetRoughness() < 0.3f &&
                     s3e2->Material.RHIMaterialAsset->GetRoughness() > 0.9f,
            "U11-A3: editing inline MeshInstance3D::RHIMaterialAsset invalidates cache without corrupting prior snapshot");

        RENDER_CHECK(RenderWorldNeedsResourceResolution(snap1, true, false),
            "U11-A3: unresolved builtin native mesh reports needing resolution");
        RenderWorld preResolved = snap1;
        preResolved.Meshes.clear();
        RENDER_CHECK(!RenderWorldNeedsResourceResolution(preResolved, true, false),
            "U11-A3: world without unresolved resources requires zero copy in RenderService::RenderView");

        // U11-A4: Idle static scene extraction keeps world.SceneRevision unchanged across repeated frames.
        const auto idle1 = ExtractRenderWorld(scene);
        const auto idle2 = ExtractRenderWorld(scene);
        const auto idle3 = ExtractRenderWorld(scene);
        RENDER_CHECK(idle1.SceneRevision == idle2.SceneRevision && idle2.SceneRevision == idle3.SceneRevision,
            "U11-A4: idle scene preserves constant effective world.SceneRevision across repeated extractions");

        SceneExtractionOptions skipSyncOpts;
        skipSyncOpts.UpdateTransforms = false;
        const auto preSynced = ExtractRenderWorld(scene, skipSyncOpts);
        RENDER_CHECK(preSynced.SceneRevision == idle3.SceneRevision,
            "U11-A4: UpdateTransforms=false reuses already-synchronized transforms without redundant walk");

        e1.GetComponent<TransformComponent>().Translation = {7.0f, 0.0f, 0.0f};
        const auto movedSnap = ExtractRenderWorld(scene);
        const auto* movedE1 = findByEntity(movedSnap, e1);
        RENDER_CHECK(movedSnap.SceneRevision > idle3.SceneRevision && movedE1 &&
                     glm::distance(glm::vec3(movedE1->WorldTransform[3]), glm::vec3(7.0f, 0.0f, 0.0f)) < 1e-4f,
            "U11-A4: transforming entity bumps effective world.SceneRevision immediately");
        return true;
    }

    static bool Test_M19_A21_RHISkinnedMeshContracts() {
        using namespace Kite::RHI;
        static_assert(sizeof(RHISkinnedVertex3D) == 96, "RHISkinnedVertex3D must remain 96 bytes");
        static_assert(sizeof(RenderPackedBoneMatrix3x4) == 48, "RenderPackedBoneMatrix3x4 must remain 48 bytes");

        RHISkinnedMeshView emptyView;
        RENDER_CHECK(!emptyView.IsValid(), "Default RHISkinnedMeshView is invalid");
        RENDER_CHECK(emptyView.GetDeviceEpoch() == 0, "Default RHISkinnedMeshView epoch is 0");
        RENDER_CHECK(emptyView.GetSubmeshCount() == 0 && emptyView.GetIndexCount() == 0,
                     "Default RHISkinnedMeshView has zero submeshes and indices");

        RHISkinnedMesh mesh;
        RENDER_CHECK(!mesh.IsValid(), "Default RHISkinnedMesh is invalid");
        RENDER_CHECK(!mesh.Init({}, {}, {}, "EmptySkinnedMesh"),
                     "RHISkinnedMesh::Init rejects empty vertices and indices");

        std::vector<RHISkinnedVertex3D> validVerts(3);
        validVerts[0].Position = glm::vec3(0.0f, 0.0f, 0.0f);
        validVerts[1].Position = glm::vec3(1.0f, 0.0f, 0.0f);
        validVerts[2].Position = glm::vec3(0.0f, 1.0f, 0.0f);
        std::vector<uint32_t> oobIndices = { 0, 1, 99 };
        RENDER_CHECK(!mesh.Init(validVerts, oobIndices, {}, "OOBIndexSkinnedMesh"),
                     "RHISkinnedMesh::Init rejects out-of-bounds vertex index");

        std::vector<RHISkinnedVertex3D> nanVerts = validVerts;
        nanVerts[1].Position.x = std::numeric_limits<float>::quiet_NaN();
        std::vector<uint32_t> validIndices = { 0, 1, 2 };
        RENDER_CHECK(!mesh.Init(nanVerts, validIndices, {}, "NaNSkinnedMesh"),
                     "RHISkinnedMesh::Init rejects non-finite vertex positions");

        RHISkinnedSubmesh badSub;
        badSub.SlotId = "slot_0";
        badSub.IndexOffset = 1;
        badSub.IndexCount = 3; // 1 + 3 > 3
        RENDER_CHECK(!mesh.Init(validVerts, validIndices, std::span<const RHISkinnedSubmesh>(&badSub, 1), "OOBSubmesh"),
                     "RHISkinnedMesh::Init rejects out-of-bounds submesh range");

        // Headless CPU test has no native RHI device initialized; Init must fail gracefully without crashing.
        RENDER_CHECK(!mesh.Init(validVerts, validIndices, {}, "NoDeviceSkinnedMesh"),
                     "RHISkinnedMesh::Init returns false cleanly when RHI device is not initialized");
        RENDER_CHECK(!mesh.CaptureView(),
                     "Unitialized RHISkinnedMesh::CaptureView returns nullptr");

        RenderSkinInstance skin;
        RENDER_CHECK(skin.RoutePolicy == SkinningRoutePolicy::VertexShader,
                     "RenderSkinInstance defaults RoutePolicy to VertexShader");
        skin.RoutePolicy = SkinningRoutePolicy::ComputePreDeformedVB;
        RENDER_CHECK(skin.RoutePolicy == SkinningRoutePolicy::ComputePreDeformedVB,
                     "RenderSkinInstance stores ComputePreDeformedVB policy");
        RENDER_CHECK(!skin.HasMotionHistory && !skin.HasValidBounds && skin.Visible,
                     "RenderSkinInstance initializes history/bounds/visibility defaults");
        return true;
    }

    static bool Test_M19_A22_SkinningABIRingAndShaderContracts() {
        using namespace Kite::RHI;

        const RHIVertexInputDesc skinnedLayout = VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc();
        RENDER_CHECK(skinnedLayout.Streams.size() == 1 &&
                     skinnedLayout.Streams[0].Stride == sizeof(RHISkinnedVertex3D) &&
                     skinnedLayout.Streams[0].Stride == 96,
                     "Canonical skinned vertex stream stride is 96 bytes");
        RENDER_CHECK(skinnedLayout.Attributes.size() == 7,
                     "Canonical skinned vertex layout has 7 attributes");
        RENDER_CHECK(skinnedLayout.Attributes[5].SemanticName == "BLENDINDICES" &&
                     skinnedLayout.Attributes[5].Location == 5 &&
                     skinnedLayout.Attributes[5].Offset == 64 &&
                     skinnedLayout.Attributes[5].Format == nri::Format::RGBA32_UINT,
                     "BLENDINDICES0 at location 5 offset 64 RGBA32_UINT");
        RENDER_CHECK(skinnedLayout.Attributes[6].SemanticName == "BLENDWEIGHT" &&
                     skinnedLayout.Attributes[6].Location == 6 &&
                     skinnedLayout.Attributes[6].Offset == 80 &&
                     skinnedLayout.Attributes[6].Format == nri::Format::RGBA32_SFLOAT,
                     "BLENDWEIGHT0 at location 6 offset 80 RGBA32_SFLOAT");

        const RHIBufferDesc dynCB = RHIBufferDesc::DynamicConstantPool(1024, 256, RHIMemoryLocation::HostUpload, "SkinCB");
        RENDER_CHECK(dynCB.Size == 262144 && dynCB.ConstantViewSize == 256 &&
                     dynCB.Usage == RHIBufferUsage::Constant,
                     "DynamicConstantPool sets per-slice 256B view size cleanly across >64KB pools");

        static_assert(sizeof(RHISkinnedDrawConstants) == 16);
        RENDER_CHECK(SkinningContract::PaletteSpace == 6 &&
                     SkinningContract::PaletteRegister == 0 &&
                     SkinningContract::PaletteFloat4sPerJoint == 3 &&
                     SkinningContract::MaxSupportedJoints == 1024 &&
                     SkinningContract::MaxD3D12RootSignatureDwords == 64,
                     "SkinningContract constants match M19 SM 6.0 ABI");

        std::string diag;
        RENDER_CHECK(RHISkinningPalettePool::ValidateJointCount(1, &diag) &&
                     RHISkinningPalettePool::ValidateJointCount(256, &diag) &&
                     RHISkinningPalettePool::ValidateJointCount(1024, &diag),
                     "ValidateJointCount accepts 1..1024 joints (including >128)");
        RENDER_CHECK(!RHISkinningPalettePool::ValidateJointCount(0, &diag) && !diag.empty(),
                     "ValidateJointCount rejects 0 joints with diagnostic");
        RENDER_CHECK(!RHISkinningPalettePool::ValidateJointCount(1025, &diag) &&
                     diag.find("1024") != std::string::npos,
                     "ValidateJointCount rejects 1025 joints with explicit 1024 limit diagnostic");

        RHISkinningPalettePool pool;
        pool.ResetStaging();
        RENDER_CHECK(pool.GetStagedJointCount() == 1 && pool.GetStagedDrawCount() == 1,
                     "ResetStaging reserves joint 0 identity and draw 0 default slice");
        std::vector<glm::vec4> currRows(300 * 3, glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
        std::vector<glm::vec4> prevDiffRows(300 * 3, glm::vec4(2.0f, 0.0f, 0.0f, 0.0f));
        const RHISkinPaletteAllocation aIdentical = pool.AppendActorPalette(currRows, currRows, 300, true, &diag);
        RENDER_CHECK(aIdentical.Valid &&
                     aIdentical.CurrJointOffset == 1 &&
                     aIdentical.PrevJointOffset == 1 &&
                     aIdentical.DrawCBOffsetBytes == 256,
                     "Identical Curr/Prev palettes share offset cleanly at 256B CB slice");

        const RHISkinPaletteAllocation aDistinct = pool.AppendActorPalette(currRows, prevDiffRows, 300, true, &diag);
        RENDER_CHECK(aDistinct.Valid &&
                     aDistinct.CurrJointOffset == 301 &&
                     aDistinct.PrevJointOffset == 601 &&
                     aDistinct.DrawCBOffsetBytes == 512,
                     "Distinct Curr/Prev 300-joint (>128) palettes allocate contiguous slices");

        std::vector<glm::vec4> tooManyRows(1025 * 3, glm::vec4(0.0f));
        const RHISkinPaletteAllocation aOverLimit = pool.AppendActorPalette(tooManyRows, {}, 1025, false, &diag);
        RENDER_CHECK(!aOverLimit.Valid && !diag.empty(),
                     "AppendActorPalette rejects 1025 joints with diagnostic");

        auto readText = [](const char* path) -> std::string {
            std::ifstream f(path);
            if (!f.is_open()) return {};
            std::stringstream ss;
            ss << f.rdbuf();
            return ss.str();
        };
        const std::string skinCommon = readText(KITE_SKINNING_COMMON_SHADER_PATH);
        const std::string fwdPBR = readText(KITE_FORWARD_PBR_SHADER_PATH);
        RENDER_CHECK(skinCommon.find("register(t0, space6)") != std::string::npos &&
                     skinCommon.find("cbuffer SkinnedDrawConstants") != std::string::npos,
                     "SkinningCommon.hlsli declares space6 palette buffer and SkinnedDrawConstants");
        RENDER_CHECK(fwdPBR.find("KITE_SKINNED_VERTEX") != std::string::npos &&
                     fwdPBR.find("VSMainSkinned") != std::string::npos &&
                     fwdPBR.find("BLENDINDICES0") != std::string::npos &&
                     fwdPBR.find("BLENDWEIGHT0") != std::string::npos,
                     "ForwardPBR.hlsl defines VSMainSkinned and 96B skinned vertex inputs");
        return true;
    }

    static bool Test_M24_A22_DecalAndProbeExtraction() {
        Scene scene;
        PerspectiveCamera cam(60.0f, 16.0f / 9.0f, 0.1f, 100.0f);
        cam.SetPosition(glm::vec3(0.0f, 0.0f, 0.0f));
        cam.SetRotation(glm::vec3(0.0f, 0.0f, 0.0f));

        Entity d1 = scene.CreateEntityWithUUID(UUID(50), "DecalB");
        d1.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, -8.0f);
        auto& dc1 = d1.AddComponent<DecalVolumeComponent>();
        dc1.Priority = 2;
        dc1.SortOrder = 1;
        dc1.MaterialPath = "materials/D1.kiteasset";

        Entity d2 = scene.CreateEntityWithUUID(UUID(25), "DecalA");
        d2.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, -6.0f);
        auto& dc2 = d2.AddComponent<DecalVolumeComponent>();
        dc2.Priority = 2;
        dc2.SortOrder = 1;
        dc2.MaterialPath = "materials/D2.kiteasset";

        Entity culled = scene.CreateEntityWithUUID(UUID(99), "DecalCulled");
        culled.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.0f, 25.0f);
        auto& dcc = culled.AddComponent<DecalVolumeComponent>();
        dcc.MaterialPath = "materials/D3.kiteasset";

        SceneExtractionOptions opts;
        opts.CameraOverride = &cam;
        const RenderWorld world = ExtractRenderWorld(scene, opts);
        RENDER_CHECK(world.Decals.size() == 2u, "Frustum culls behind-camera decal while keeping visible ones");
        RENDER_CHECK(world.Decals[0].StableUUID == UUID(25) && world.Decals[1].StableUUID == UUID(50),
                     "Equal Priority/SortOrder decals sort deterministically by ascending StableUUID");
        return true;
    }

} // namespace Kite::RenderTests

bool RunRenderWorldExtractionUnitTests() {
    std::cout << "  [RenderWorld] Running RenderWorld extraction unit tests...\n";
    if (!Kite::RenderTests::Test_OwnedSnapshotValues()) return false;
    if (!Kite::RenderTests::Test_U11_A3_ExtractionReusesImmutableMaterialSnapshots()) return false;
    if (!Kite::RenderTests::Test_RenderWorldEmptyScene()) return false;
    if (!Kite::RenderTests::Test_RenderWorldMeshAndMaterialExtraction()) return false;
    if (!Kite::RenderTests::Test_RenderWorldNestedTransforms()) return false;
    if (!Kite::RenderTests::Test_RenderWorldLightsAndSkyboxExtraction()) return false;
    if (!Kite::RenderTests::Test_SkyBackgroundDoesNotImplyLighting()) return false;
    if (!Kite::RenderTests::Test_RenderWorldImmutabilityAndIsolation()) return false;
    if (!Kite::RenderTests::Test_M19_A21_RHISkinnedMeshContracts()) return false;
    if (!Kite::RenderTests::Test_M19_A22_SkinningABIRingAndShaderContracts()) return false;
    if (!Kite::RenderTests::Test_M24_A22_DecalAndProbeExtraction()) return false;
    std::cout << "  [RenderWorld] All RenderWorld extraction unit tests passed.\n";
    return true;
}
