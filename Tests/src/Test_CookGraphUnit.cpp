#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AssetDSL.hpp>
#include <Kite/CookGraph.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>
#include <Kite/VFXAssetCodec.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#define CG_CHECK(cond, msg)                                                           \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::cerr << "[FAIL] " << (msg) << " (" << __FILE__ << ":" << __LINE__    \
                      << ")\n";                                                       \
            return false;                                                             \
        }                                                                             \
    } while (0)

namespace {

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const std::string& tag) {
            const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
            Root = std::filesystem::temp_directory_path() / (tag + "_" + std::to_string(tick));
            std::filesystem::create_directories(Root);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool ContainsPath(const std::vector<std::string>& list, const std::string& target) {
        return std::find(list.begin(), list.end(), target) != list.end();
    }

    bool HasDiagnosticCode(const Kite::CookGraph& graph, const std::string& code) {
        for (const auto& d : graph.Diagnostics) {
            if (d.Code == code) return true;
        }
        return false;
    }

    std::string ReadFixtureMaterialGraphText() {
        const auto p = std::filesystem::path(KITE_TEST_SOURCE_DIR) /
                       "Tests" / "Fixtures" / "MaterialGraph" / "M_RustMetal.kiteasset";
        return Kite::FileSystem::ReadTextFile(p);
    }

    // 1. Multi-domain transitive closure, EditorOnly pruning (exclusive vs shared), Animation retarget/raw strip, Plugins
    bool TestMultiDomainClosureAndEditorOnlyPruning() {
        using namespace Kite;
        ScopedTempDir sandbox("kite_cg_closure");
        const auto root = sandbox.Root;
        const auto assets = root / "assets";
        const auto projPath = root / "Game.kiteproj";

        std::filesystem::create_directories(assets / "scenes");
        std::filesystem::create_directories(assets / "prefabs");
        std::filesystem::create_directories(assets / "materials");
        std::filesystem::create_directories(assets / "textures");
        std::filesystem::create_directories(assets / "ui");
        std::filesystem::create_directories(assets / "fonts");
        std::filesystem::create_directories(assets / "anim");
        std::filesystem::create_directories(assets / "meshes");
        std::filesystem::create_directories(assets / "vfx");
        std::filesystem::create_directories(assets / "audio");
        std::filesystem::create_directories(assets / "dyn");
        std::filesystem::create_directories(root / "Scripts");
        std::filesystem::create_directories(root / "Plugins" / "PackOverlay" / "Payload");

        FileSystem::WriteTextFile(projPath,
            "Project:\n"
            "  SchemaVersion: 2\n"
            "  Name: GraphClosureTest\n"
            "  StartScene: scenes/Start.kitescene\n"
            "  AssetDirectory: assets\n"
            "  IncludedScenes:\n"
            "    - scenes/Arena.kitescene\n"
            "  DynamicAssetRoots:\n"
            "    - dyn\n"
            "  Plugins:\n"
            "    - test.overlay\n");

        FileSystem::WriteTextFile(root / "Scripts" / "PlayerMoveScript.hpp",
            "#pragma once\n"
            "class PlayerMoveScript {};\n"
            "KITE_REGISTER_SCRIPT(PlayerMoveScript)\n");

        FileSystem::WriteTextFile(root / "Plugins" / "PackOverlay" / "PackOverlay.kiteplugin",
            R"({"schema":1,"id":"test.overlay","name":"PackOverlay","version":"1.0.0","modules":[{"name":"OverlayData","kind":"content","sourceRoot":"Payload"}]})");
        FileSystem::WriteTextFile(root / "Plugins" / "PackOverlay" / "Payload" / "overlay_sound.wav", "RIFF_OVERLAY");

        // Dummy image & audio & font & geometry payloads
        FileSystem::WriteTextFile(assets / "textures" / "albedo.png", "PNG_ALBEDO");
        FileSystem::WriteTextFile(assets / "textures" / "normal.png", "PNG_NORMAL");
        FileSystem::WriteTextFile(assets / "textures" / "shared_helper.png", "PNG_SHARED");
        FileSystem::WriteTextFile(assets / "textures" / "editor_gizmo_only.png", "PNG_ED_ONLY");
        FileSystem::WriteTextFile(assets / "textures" / "vfx_spark.png", "PNG_VFX");
        FileSystem::WriteTextFile(assets / "textures" / "vfx_preview_only.png", "PNG_VFX_ED");
        FileSystem::WriteTextFile(assets / "textures" / "ui_badge.png", "PNG_UI");
        FileSystem::WriteTextFile(assets / "textures" / "rust.png", "PNG_MG");
        FileSystem::WriteTextFile(assets / "textures" / "unused_orphan.png", "PNG_ORPHAN");
        FileSystem::WriteTextFile(assets / "fonts" / "HUD.ttf", "TTF_HUD");
        FileSystem::WriteTextFile(assets / "audio" / "boom.wav", "RIFF_BOOM");
        FileSystem::WriteTextFile(assets / "meshes" / "hero.skelgeom", "SKELGEOM");
        FileSystem::WriteTextFile(assets / "meshes" / "hero_raw.fbx", "FBX_RAW");
        FileSystem::WriteTextFile(assets / "dyn" / "spawnable.txt", "DYNAMIC");

        // Material + MaterialGraph (reuse valid graph structure)
        FileSystem::WriteTextFile(assets / "materials" / "M_Prop.kiteasset",
            "# KiteFileIdentity: 1 3001\n"
            "Material {\n"
            "  schemaVersion: 1\n"
            "  albedoMap: \"textures/albedo.png\"\n"
            "  normalMap: \"textures/normal.png\"\n"
            "}\n");
        FileSystem::WriteTextFile(assets / "materials" / "M_Shared.kiteasset",
            "# KiteFileIdentity: 1 3002\n"
            "Material {\n"
            "  schemaVersion: 1\n"
            "  albedoMap: \"textures/shared_helper.png\"\n"
            "}\n");
        FileSystem::WriteTextFile(assets / "materials" / "M_EdOnly.kiteasset",
            "# KiteFileIdentity: 1 3003\n"
            "Material {\n"
            "  schemaVersion: 1\n"
            "  albedoMap: \"textures/editor_gizmo_only.png\"\n"
            "}\n");

        // Animation assets (M19): Skeleton, SkeletalMesh (with raw SourceImportPath), Clip (with RetargetProvenance), Controller
        SkeletonDefinition skelDef;
        skelDef.Id = "1111";
        skelDef.Name = "HeroSkel";
        Bone rootBone;
        rootBone.ID = 0;
        rootBone.Name = "Hips";
        skelDef.Bones.push_back(rootBone);
        skelDef.CompatibilitySignature = SkeletonDefinition::ComputeSignature(skelDef.Bones);
        CG_CHECK(AnimationAssetCodec::SaveSkeleton((assets / "anim" / "Hero.kiteasset").string(), skelDef), "Save Skeleton");

        SkeletalMeshDefinition meshDef;
        meshDef.Id = "2222";
        meshDef.Name = "HeroMesh";
        meshDef.SkeletonRef = "anim/Hero.kiteasset";
        meshDef.GeometryRef = "meshes/hero.skelgeom";
        meshDef.SourceImportPath = "meshes/hero_raw.fbx"; // Must be classified EditorOnly!
        SkeletalMaterialSlot matSlot;
        matSlot.Id = "0";
        matSlot.Name = "Body";
        matSlot.DefaultMaterialRef = "materials/M_Prop.kiteasset";
        meshDef.MaterialSlots.push_back(matSlot);
        CG_CHECK(AnimationAssetCodec::SaveSkeletalMesh((assets / "anim" / "HeroMesh.kiteasset").string(), meshDef), "Save SkeletalMesh");

        AnimationClipDefinition clipDef;
        clipDef.Id = "3333";
        clipDef.Name = "Idle";
        clipDef.SkeletonRef = "anim/Hero.kiteasset";
        clipDef.CompatibilitySignature = skelDef.CompatibilitySignature;
        clipDef.Duration = 1.0f;
        AnimationChannel ch;
        ch.BoneName = "Hips";
        ch.Rotations.push_back({ 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) });
        clipDef.Channels.push_back(ch);
        AnimationRetargetProvenance prov;
        prov.SourceClipRef = "anim/SrcClip.kiteasset";
        prov.SourceSkeletonRef = "anim/SrcSkel.kiteasset";
        prov.RetargetProfileRef = "anim/HeroRetarget.kiteasset";
        clipDef.RetargetProvenance = prov;
        CG_CHECK(AnimationAssetCodec::SaveAnimationClip((assets / "anim" / "Idle.kiteasset").string(), clipDef), "Save Clip");

        AnimatorControllerDefinition ctrlDef;
        ctrlDef.Id = "4444";
        ctrlDef.Name = "HeroCtrl";
        ctrlDef.SkeletonRef = "anim/Hero.kiteasset";
        ctrlDef.CompatibilitySignature = skelDef.CompatibilitySignature;
        StateDefinition st;
        st.Id = "5555";
        st.Name = "Idle";
        st.MotionAssetRef = "anim/Idle.kiteasset";
        ctrlDef.EntryStateId = st.Id;
        ctrlDef.States.push_back(st);
        CG_CHECK(AnimationAssetCodec::SaveAnimatorController((assets / "anim" / "HeroCtrl.kiteasset").string(), ctrlDef), "Save Ctrl");

        // Verify EnumerateAnimationDependencies directly
        const auto meshDeps = AnimationAssetCodec::EnumerateAnimationDependencies(meshDef);
        bool sawSkel = false, sawGeom = false, sawMat = false, sawRawEdOnly = false;
        for (const auto& d : meshDeps) {
            if (d.TargetKind == AnimationDependencyKind::Skeleton && d.RequiredForRuntime) sawSkel = true;
            if (d.TargetKind == AnimationDependencyKind::SkeletalGeometry && d.RequiredForRuntime) sawGeom = true;
            if (d.TargetKind == AnimationDependencyKind::Material && d.RequiredForRuntime) sawMat = true;
            if (d.TargetKind == AnimationDependencyKind::SourceImport && !d.RequiredForRuntime) sawRawEdOnly = true;
        }
        CG_CHECK(sawSkel && sawGeom && sawMat && sawRawEdOnly,
                 "EnumerateAnimationDependencies classifies runtime vs EditorOnly raw import cleanly");

        // M18 Canvas
        FileSystem::WriteTextFile(assets / "ui" / "HUD.kiteasset",
            "# KiteFileIdentity: 1 4001\n"
            "Canvas {\n"
            "  id: \"root\"\n"
            "  Image { id: \"badge\" texture: \"textures/ui_badge.png\" }\n"
            "  Image { id: \"rtPrev\" texture: \"rt://minimap\" }\n"
            "  Text { id: \"lbl\" text: \"{score}\" font: \"fonts/HUD.ttf\" }\n"
            "}\n");

        // M20 VFX
        ParticleEffectDefinition vfxDef;
        vfxDef.Name = "Burst";
        EmitterDefinition emitter;
        emitter.Id = "SparkEmitter";
        emitter.Name = "SparkEmitter";
        emitter.Resources.UseTexture = true;
        emitter.Resources.TexturePath = "textures/vfx_spark.png";
        vfxDef.Emitters.push_back(emitter);
        vfxDef.EditorLayout.EditorOnlyRefs.push_back("textures/vfx_preview_only.png");
        CG_CHECK(VFXAssetCodec::SaveToFile((assets / "vfx" / "Burst.kiteasset").string(), vfxDef),
                 "Save M20 VFX asset");

        // Base Prefab + Variant Prefab
        FileSystem::WriteTextFile(assets / "prefabs" / "BaseHero.kiteasset",
            "# KiteFileIdentity: 1 6001\n"
            "Prefab {\n"
            "  schemaVersion: 1\n"
            "  name: \"BaseHero\"\n"
            "  rootNodeUUID: 1\n"
            "  Node {\n"
            "    nodeUUID: 1\n"
            "    parentUUID: 0\n"
            "    tag: \"HeroRoot\"\n"
            "    Component {\n"
            "      name: \"SkeletalMeshComponent\"\n"
            "      Property { path: \"AssetPath\" type: \"string\" value: \"anim/HeroMesh.kiteasset\" }\n"
            "    }\n"
            "    Component {\n"
            "      name: \"AnimatorComponent\"\n"
            "      Property { path: \"ControllerPath\" type: \"string\" value: \"anim/HeroCtrl.kiteasset\" }\n"
            "    }\n"
            "    Component {\n"
            "      name: \"ScriptStackComponent\"\n"
            "      Property { path: \"Slots[0].ScriptName\" type: \"string\" value: \"PlayerMoveScript\" }\n"
            "    }\n"
            "  }\n"
            "}\n");

        FileSystem::WriteTextFile(assets / "prefabs" / "HeroVariant.kiteasset",
            "# KiteFileIdentity: 1 6002\n"
            "Prefab {\n"
            "  schemaVersion: 1\n"
            "  name: \"HeroVariant\"\n"
            "  basePrefabUUID: 6001\n"
            "  basePrefabRef: \"prefabs/BaseHero.kiteasset\"\n"
            "  AddedNode {\n"
            "    nodeUUID: 2\n"
            "    parentUUID: 1\n"
            "    tag: \"FxNode\"\n"
            "    Component {\n"
            "      name: \"VFXComponent\"\n"
            "      Property { path: \"BindingMode\" type: \"string\" value: \"Reference\" }\n"
            "      Property { path: \"EffectRef\" type: \"string\" value: \"vfx/Burst.kiteasset\" }\n"
            "    }\n"
            "  }\n"
            "}\n");

        // StartScene: Variant instance + Audio + UI + EditorOnly parent hiding child M_EdOnly & shared M_Shared
        FileSystem::WriteTextFile(assets / "scenes" / "Start.kitescene",
            "Scene: Start\n"
            "Entities:\n"
            "  - Entity: 100\n"
            "    TagComponent:\n      Tag: HeroInstance\n"
            "    TransformComponent:\n      Translation: [0, 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
            "    PrefabInstanceComponent:\n"
            "      SourceUUID: 6002\n"
            "      SourceAssetPath: prefabs/HeroVariant.kiteasset\n"
            "      InstanceNodeUUID: 1\n"
            "      IsRoot: true\n"
            "  - Entity: 200\n"
            "    TagComponent:\n      Tag: HUD\n"
            "    TransformComponent:\n      Translation: [0, 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
            "    UICanvasComponent:\n      AssetPath: ui/HUD.kiteasset\n"
            "  - Entity: 300\n"
            "    TagComponent:\n      Tag: EditorParent\n"
            "    TransformComponent:\n      Translation: [0, 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
            "    EntityStateComponent:\n      EditorOnly: true\n"
            "    MaterialComponent:\n      AssetPath: materials/M_Shared.kiteasset\n"
            "  - Entity: 301\n"
            "    TagComponent:\n      Tag: EditorChildInherited\n"
            "    TransformComponent:\n      Translation: [0, 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
            "    HierarchyComponent:\n      ParentUUID: 300\n"
            "    MaterialComponent:\n      AssetPath: materials/M_EdOnly.kiteasset\n");

        // Arena (IncludedScenes): uses M_Shared as runtime & overlay wav
        FileSystem::WriteTextFile(assets / "scenes" / "Arena.kitescene",
            "Scene: Arena\n"
            "Entities:\n"
            "  - Entity: 400\n"
            "    TagComponent:\n      Tag: ArenaFloor\n"
            "    TransformComponent:\n      Translation: [0, 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
            "    MaterialComponent:\n      AssetPath: materials/M_Shared.kiteasset\n"
            "    AudioSourceComponent:\n      AssetPath: Plugins/test.overlay/overlay_sound.wav\n");

        CookSnapshot snap1, snap2;
        CookGraph graph1, graph2;
        CookGraphBuildOptions opts;
        CG_CHECK(CookGraphBuilder::BuildFromProject(projPath, snap1, graph1, opts),
                 "Valid multi-domain CookGraph builds with zero errors");
        CG_CHECK(CookGraphBuilder::BuildFromProject(projPath, snap2, graph2, opts),
                 "Repeat CookGraph build succeeds");

        // Determinism check
        CG_CHECK(graph1.EntryRoots == graph2.EntryRoots &&
                 graph1.ReachableRuntimeAssets == graph2.ReachableRuntimeAssets &&
                 graph1.EditorOnlyExcludedAssets == graph2.EditorOnlyExcludedAssets &&
                 graph1.ReferencedScriptSymbols == graph2.ReferencedScriptSymbols &&
                 graph1.Edges == graph2.Edges,
                 "CookGraph produces identical deterministic outputs across runs");

        // Runtime closure check
        for (const char* expected : {
                 "scenes/Start.kitescene", "scenes/Arena.kitescene", "dyn/spawnable.txt",
                 "prefabs/HeroVariant.kiteasset", "prefabs/BaseHero.kiteasset",
                 "anim/HeroMesh.kiteasset", "anim/Hero.kiteasset", "anim/HeroCtrl.kiteasset", "anim/Idle.kiteasset",
                 "meshes/hero.skelgeom", "materials/M_Prop.kiteasset", "materials/M_Shared.kiteasset",
                 "textures/albedo.png", "textures/normal.png", "textures/shared_helper.png",
                 "ui/HUD.kiteasset", "textures/ui_badge.png", "fonts/HUD.ttf",
                 "vfx/Burst.kiteasset", "textures/vfx_spark.png",
                 "Plugins/test.overlay/overlay_sound.wav" }) {
            CG_CHECK(ContainsPath(graph1.ReachableRuntimeAssets, expected),
                     std::string("ReachableRuntimeAssets contains ") + expected);
        }

        // Exclusions: EditorOnly subtree child M_EdOnly & texture, VFX preview, raw FBX, retarget provenance, orphan
        CG_CHECK(graph1.PrunedEditorOnlyEntityCount >= 2, "EditorOnly parent + child entities pruned");
        CG_CHECK(!ContainsPath(graph1.ReachableRuntimeAssets, "materials/M_EdOnly.kiteasset") &&
                 !ContainsPath(graph1.ReachableRuntimeAssets, "textures/editor_gizmo_only.png") &&
                 !ContainsPath(graph1.ReachableRuntimeAssets, "textures/vfx_preview_only.png") &&
                 !ContainsPath(graph1.ReachableRuntimeAssets, "meshes/hero_raw.fbx") &&
                 !ContainsPath(graph1.ReachableRuntimeAssets, "textures/unused_orphan.png"),
                 "Exclusive EditorOnly, raw DCC, and unreferenced orphans excluded from ReachableRuntimeAssets");

        // Shared asset referenced by both EditorOnly & Arena runtime remains included!
        CG_CHECK(ContainsPath(graph1.ReachableRuntimeAssets, "materials/M_Shared.kiteasset") &&
                 ContainsPath(graph1.ReachableRuntimeAssets, "textures/shared_helper.png"),
                 "Shared asset referenced by runtime + EditorOnly remains in ReachableRuntimeAssets");

        CG_CHECK(ContainsPath(graph1.EditorOnlyExcludedAssets, "materials/M_EdOnly.kiteasset") &&
                 ContainsPath(graph1.EditorOnlyExcludedAssets, "textures/vfx_preview_only.png") &&
                 ContainsPath(graph1.EditorOnlyExcludedAssets, "meshes/hero_raw.fbx"),
                 "EditorOnlyExcludedAssets records stripped exclusive EditorOnly/raw targets");

        CG_CHECK(ContainsPath(graph1.ReferencedScriptSymbols, "PlayerMoveScript"),
                 "PlayerMoveScript validated cleanly");
        return true;
    }

    // 2. Texture usage conflict (raw PNG sRGB vs Linear) vs TextureDescriptor isolation
    bool TestTextureUsageConflictAndDescriptorResolution() {
        using namespace Kite;
        ScopedTempDir sandbox("kite_cg_texconflict");
        const auto root = sandbox.Root;
        const auto assets = root / "assets";
        const auto projPath = root / "TexTest.kiteproj";
        std::filesystem::create_directories(assets / "scenes");
        std::filesystem::create_directories(assets / "materials");
        std::filesystem::create_directories(assets / "textures");

        FileSystem::WriteTextFile(projPath,
            "Project:\n  SchemaVersion: 2\n  Name: TexConflict\n  StartScene: scenes/Main.kitescene\n  AssetDirectory: assets\n");
        FileSystem::WriteTextFile(assets / "textures" / "shared.png", "PNG");
        FileSystem::WriteTextFile(assets / "materials" / "M_Color.kiteasset",
            "# KiteFileIdentity: 1 7001\nMaterial {\n  schemaVersion: 1\n  albedoMap: \"textures/shared.png\"\n}\n");
        FileSystem::WriteTextFile(assets / "materials" / "M_Linear.kiteasset",
            "# KiteFileIdentity: 1 7002\nMaterial {\n  schemaVersion: 1\n  normalMap: \"textures/shared.png\"\n}\n");
        FileSystem::WriteTextFile(assets / "scenes" / "Main.kitescene",
            "Scene: Main\nEntities:\n"
            "  - Entity: 1\n    TagComponent:\n      Tag: A\n"
            "    TransformComponent:\n      Translation: [0,0,0]\n      Rotation: [1,0,0,0]\n      Scale: [1,1,1]\n"
            "    MaterialComponent:\n      AssetPath: materials/M_Color.kiteasset\n"
            "  - Entity: 2\n    TagComponent:\n      Tag: B\n"
            "    TransformComponent:\n      Translation: [0,0,0]\n      Rotation: [1,0,0,0]\n      Scale: [1,1,1]\n"
            "    MaterialComponent:\n      AssetPath: materials/M_Linear.kiteasset\n");

        CookSnapshot snap;
        CookGraph graph;
        CG_CHECK(!CookGraphBuilder::BuildFromProject(projPath, snap, graph),
                 "Conflicting raw texture usage fails graph validation");
        CG_CHECK(HasDiagnosticCode(graph, "LINT_CONFLICTING_TEXTURE_USAGE"),
                 "Emits LINT_CONFLICTING_TEXTURE_USAGE");

        // Now wrap via two separate TextureDescriptor .kiteasset assets -> conflict resolved cleanly!
        FileSystem::WriteTextFile(assets / "textures" / "shared_color.kiteasset",
            "# KiteFileIdentity: 1 7003\nTextureDescriptor {\n  name: \"SharedColor\"\n  source: \"textures/shared.png\"\n  type: \"Color\"\n}\n");
        FileSystem::WriteTextFile(assets / "textures" / "shared_norm.kiteasset",
            "# KiteFileIdentity: 1 7004\nTextureDescriptor {\n  name: \"SharedNorm\"\n  source: \"textures/shared.png\"\n  type: \"NormalMap\"\n}\n");
        FileSystem::WriteTextFile(assets / "materials" / "M_Color.kiteasset",
            "# KiteFileIdentity: 1 7001\nMaterial {\n  schemaVersion: 1\n  albedoMap: \"textures/shared_color.kiteasset\"\n}\n");
        FileSystem::WriteTextFile(assets / "materials" / "M_Linear.kiteasset",
            "# KiteFileIdentity: 1 7002\nMaterial {\n  schemaVersion: 1\n  normalMap: \"textures/shared_norm.kiteasset\"\n}\n");

        CG_CHECK(CookGraphBuilder::BuildFromProject(projPath, snap, graph) &&
                 !HasDiagnosticCode(graph, "LINT_CONFLICTING_TEXTURE_USAGE"),
                 "Separate TextureDescriptors allow shared raw PNG without conflict");
        return true;
    }

    // 3. Cycle, Unresolved Override, Overlay Collision, Path Escape, Raw DCC / Retarget Leak, Missing Script Symbol
    bool TestGraphNegativeGuards() {
        using namespace Kite;

        // A) Prefab inheritance cycle
        {
            ScopedTempDir s("kite_cg_cycle");
            const auto a = s.Root / "assets";
            std::filesystem::create_directories(a / "scenes");
            std::filesystem::create_directories(a / "prefabs");
            const auto proj = s.Root / "P.kiteproj";
            FileSystem::WriteTextFile(proj, "Project:\n  SchemaVersion: 2\n  StartScene: scenes/S.kitescene\n  AssetDirectory: assets\n");
            FileSystem::WriteTextFile(a / "prefabs" / "A.kiteasset",
                "# KiteFileIdentity: 1 8001\nPrefab {\n  schemaVersion: 1\n  basePrefabUUID: 8002\n  basePrefabRef: \"prefabs/B.kiteasset\"\n  rootNodeUUID: 1\n}\n");
            FileSystem::WriteTextFile(a / "prefabs" / "B.kiteasset",
                "# KiteFileIdentity: 1 8002\nPrefab {\n  schemaVersion: 1\n  basePrefabUUID: 8001\n  basePrefabRef: \"prefabs/A.kiteasset\"\n  rootNodeUUID: 1\n}\n");
            FileSystem::WriteTextFile(a / "scenes" / "S.kitescene",
                "Scene: S\nEntities:\n  - Entity: 10\n    TagComponent:\n      Tag: X\n"
                "    TransformComponent:\n      Translation: [0,0,0]\n      Rotation: [1,0,0,0]\n      Scale: [1,1,1]\n"
                "    PrefabInstanceComponent:\n      SourceUUID: 8001\n      SourceAssetPath: prefabs/A.kiteasset\n      IsRoot: true\n");
            CookSnapshot snap;
            CookGraph g;
            CG_CHECK(!CookGraphBuilder::BuildFromProject(proj, snap, g) && HasDiagnosticCode(g, "LINT_PREFAB_CYCLE"),
                     "Prefab cycle emits LINT_PREFAB_CYCLE");
        }

        // B) Unresolved prefab override
        {
            ScopedTempDir s("kite_cg_unresolved");
            const auto a = s.Root / "assets";
            std::filesystem::create_directories(a / "scenes");
            std::filesystem::create_directories(a / "prefabs");
            const auto proj = s.Root / "P.kiteproj";
            FileSystem::WriteTextFile(proj, "Project:\n  SchemaVersion: 2\n  StartScene: scenes/S.kitescene\n  AssetDirectory: assets\n");
            FileSystem::WriteTextFile(a / "prefabs" / "Base.kiteasset",
                "# KiteFileIdentity: 1 8010\nPrefab {\n  schemaVersion: 1\n  rootNodeUUID: 1\n  Node {\n    nodeUUID: 1\n    parentUUID: 0\n  }\n}\n");
            FileSystem::WriteTextFile(a / "prefabs" / "Var.kiteasset",
                "# KiteFileIdentity: 1 8011\nPrefab {\n  schemaVersion: 1\n  basePrefabUUID: 8010\n  basePrefabRef: \"prefabs/Base.kiteasset\"\n"
                "  PropertyOverride {\n    targetNodeUUID: 9999\n    component: \"TagComponent\"\n    path: \"Tag\"\n    type: \"string\"\n    value: \"Stale\"\n    remove: false\n  }\n}\n");
            FileSystem::WriteTextFile(a / "scenes" / "S.kitescene",
                "Scene: S\nEntities:\n  - Entity: 10\n    TagComponent:\n      Tag: X\n"
                "    TransformComponent:\n      Translation: [0,0,0]\n      Rotation: [1,0,0,0]\n      Scale: [1,1,1]\n"
                "    PrefabInstanceComponent:\n      SourceUUID: 8011\n      SourceAssetPath: prefabs/Var.kiteasset\n      IsRoot: true\n");
            CookSnapshot snap;
            CookGraph g;
            CG_CHECK(!CookGraphBuilder::BuildFromProject(proj, snap, g) && HasDiagnosticCode(g, "LINT_UNRESOLVED_PREFAB_OVERRIDE"),
                     "Stale variant override emits LINT_UNRESOLVED_PREFAB_OVERRIDE");
        }

        // C) Plugin overlay collision, missing script, path escape, and raw DCC reference
        {
            ScopedTempDir s("kite_cg_neg");
            const auto a = s.Root / "assets";
            std::filesystem::create_directories(a / "scenes");
            std::filesystem::create_directories(a / "Plugins" / "test.dup");
            std::filesystem::create_directories(s.Root / "Plugins" / "Dup" / "Content");
            const auto proj = s.Root / "P.kiteproj";
            FileSystem::WriteTextFile(proj,
                "Project:\n  SchemaVersion: 2\n  StartScene: scenes/S.kitescene\n  AssetDirectory: assets\n  Plugins:\n    - test.dup\n");
            FileSystem::WriteTextFile(s.Root / "Plugins" / "Dup" / "Dup.kiteplugin",
                R"({"schema":1,"id":"test.dup","name":"Dup","version":"1.0.0","modules":[{"name":"DupContent","kind":"content","sourceRoot":"Content"}]})");
            FileSystem::WriteTextFile(s.Root / "Plugins" / "Dup" / "Content" / "clash.txt", "PLUGIN");
            FileSystem::WriteTextFile(a / "Plugins" / "test.dup" / "clash.txt", "AUTHORED");
            FileSystem::WriteTextFile(a / "scenes" / "S.kitescene",
                "Scene: S\nEntities:\n"
                "  - Entity: 10\n    TagComponent:\n      Tag: X\n"
                "    TransformComponent:\n      Translation: [0,0,0]\n      Rotation: [1,0,0,0]\n      Scale: [1,1,1]\n"
                "    MeshInstance3D:\n      AssetPath: ../../outside.fbx\n"
                "    ScriptStackComponent:\n      - Slot: 1\n        ScriptName: MissingGameplayScript\n"
                "  - Entity: 11\n    TagComponent:\n      Tag: Y\n"
                "    TransformComponent:\n      Translation: [0,0,0]\n      Rotation: [1,0,0,0]\n      Scale: [1,1,1]\n"
                "    MeshInstance3D:\n      AssetPath: models/raw.glb\n");
            CookSnapshot snap;
            CookGraph g;
            CG_CHECK(!CookGraphBuilder::BuildFromProject(proj, snap, g) &&
                     HasDiagnosticCode(g, "LINT_OVERLAY_COLLISION") &&
                     HasDiagnosticCode(g, "LINT_PATH_ESCAPE") &&
                     HasDiagnosticCode(g, "LINT_MISSING_SCRIPT_SYMBOL") &&
                     HasDiagnosticCode(g, "LINT_RAW_DCC_LEAK"),
                     "Overlay collision, path escape, missing script, and raw DCC leak all detected");
        }

        return true;
    }

    bool TestPhysicsColliderEdgesAndEditorOnlyPruning() {
        using namespace Kite;
        ScopedTempDir s("kite_cg_phys");
        const auto root = s.Root;
        const auto assets = root / "assets";
        std::filesystem::create_directories(assets / "scenes");
        std::filesystem::create_directories(assets / "prefabs");
        std::filesystem::create_directories(assets / "meshes");
        std::filesystem::create_directories(assets / "materials");
        std::filesystem::create_directories(assets / "shapes");
        std::filesystem::create_directories(assets / "ragdolls");

        const auto proj = root / "Game.kiteproj";
        FileSystem::WriteTextFile(proj,
            "Project:\n"
            "  SchemaVersion: 2\n"
            "  StartScene: scenes/Arena.kitescene\n"
            "  AssetDirectory: assets\n");

        FileSystem::WriteTextFile(assets / "meshes" / "ArenaFloor.kite", "KITE_MESH_PLACEHOLDER");
        FileSystem::WriteTextFile(assets / "meshes" / "DynamicCrate.kite", "KITE_MESH_PLACEHOLDER");
        FileSystem::WriteTextFile(assets / "meshes" / "EditorGizmo.kite", "KITE_MESH_PLACEHOLDER");
        FileSystem::WriteTextFile(assets / "meshes" / "CompoundPart.kite", "KITE_MESH_PLACEHOLDER");
        FileSystem::WriteTextFile(assets / "meshes" / "SharedHull.kite", "KITE_MESH_PLACEHOLDER");

        FileSystem::WriteTextFile(assets / "materials" / "RuntimeMat.kiteasset",
            "# KiteFileIdentity: 1 9101\nPhysicsMaterial {\n  schemaVersion: 1\n  friction: 0.7\n}\n");
        FileSystem::WriteTextFile(assets / "materials" / "UuidMat.kiteasset",
            "# KiteFileIdentity: 1 9102\nPhysicsMaterial {\n  schemaVersion: 1\n  friction: 0.9\n}\n");
        FileSystem::WriteTextFile(assets / "materials" / "SharedMat.kiteasset",
            "# KiteFileIdentity: 1 9103\nPhysicsMaterial {\n  schemaVersion: 1\n  restitution: 0.6\n}\n");
        FileSystem::WriteTextFile(assets / "materials" / "EditorOnlyMat.kiteasset",
            "# KiteFileIdentity: 1 9104\nPhysicsMaterial {\n  schemaVersion: 1\n  friction: 0.1\n}\n");
        FileSystem::WriteTextFile(assets / "shapes" / "ExplicitSub.kitephys", "KITE_PHYS_PLACEHOLDER");
        FileSystem::WriteTextFile(assets / "ragdolls" / "Hero.kiteasset",
            "# KiteFileIdentity: 1 9105\nPhysicsMaterial {\n  schemaVersion: 1\n}\n");

        FileSystem::WriteTextFile(assets / "prefabs" / "Crate.kiteasset",
            "# KiteFileIdentity: 1 9201\n"
            "Prefab {\n"
            "  schemaVersion: 1\n"
            "  rootNodeUUID: 1\n"
            "  Node {\n"
            "    nodeUUID: 1\n"
            "    parentUUID: 0\n"
            "    Component {\n"
            "      type: \"MeshInstance3D\"\n"
            "      Property { path: \"AssetPath\" kind: \"string\" value: \"meshes/DynamicCrate.kite\" }\n"
            "    }\n"
            "    Component {\n"
            "      type: \"RigidBody3D\"\n"
            "      Property { path: \"MotionType\" kind: \"string\" value: \"Dynamic\" }\n"
            "    }\n"
            "    Component {\n"
            "      type: \"CollisionShape3D\"\n"
            "      Property { path: \"ShapeType\" kind: \"string\" value: \"ConvexHull\" }\n"
            "      Property { path: \"PhysicsMaterialAsset\" kind: \"uint64\" value: 9102 }\n"
            "    }\n"
            "  }\n"
            "  Node {\n"
            "    nodeUUID: 2\n"
            "    parentUUID: 1\n"
            "    Component {\n"
            "      type: \"EntityStateComponent\"\n"
            "      Property { path: \"EditorOnly\" kind: \"bool\" value: true }\n"
            "    }\n"
            "    Component {\n"
            "      type: \"CollisionShape3D\"\n"
            "      Property { path: \"ShapeType\" kind: \"string\" value: \"Box\" }\n"
            "      Property { path: \"PhysicsMaterialPath\" kind: \"string\" value: \"materials/EditorOnlyMat.kiteasset\" }\n"
            "    }\n"
            "  }\n"
            "}\n");

        FileSystem::WriteTextFile(assets / "scenes" / "Arena.kitescene",
            "# KiteFileIdentity: 1 9001\n"
            "Scene: Arena\n"
            "Entities:\n"
            "  - Entity: 10\n"
            "    TagComponent:\n"
            "      Tag: Floor\n"
            "    TransformComponent:\n"
            "      Translation: [0, 0, 0]\n"
            "      Rotation: [1, 0, 0, 0]\n"
            "      Scale: [1, 1, 1]\n"
            "    MeshInstance3D:\n"
            "      AssetPath: meshes/ArenaFloor.kite\n"
            "    RigidBody3D:\n"
            "      MotionType: Static\n"
            "    CollisionShape3D:\n"
            "      ShapeType: Mesh\n"
            "      PhysicsMaterialPath: materials/RuntimeMat.kiteasset\n"
            "  - Entity: 11\n"
            "    TagComponent:\n"
            "      Tag: CompoundActor\n"
            "    TransformComponent:\n"
            "      Translation: [2, 0, 0]\n"
            "      Rotation: [1, 0, 0, 0]\n"
            "      Scale: [1, 1, 1]\n"
            "    MeshInstance3D:\n"
            "      AssetPath: meshes/SharedHull.kite\n"
            "    RigidBody3D:\n"
            "      MotionType: Dynamic\n"
            "    CompoundCollider3D:\n"
            "      SubShapeCount: 2\n"
            "      SubShape_0_ShapeType: ConvexHull\n"
            "      SubShape_0_PhysicsMaterialPath: materials/SharedMat.kiteasset\n"
            "      SubShape_1_ShapeType: Mesh\n"
            "      SubShape_1_CookedShapePath: shapes/ExplicitSub.kitephys\n"
            "    RagdollComponent:\n"
            "      RagdollAssetPath: ragdolls/Hero.kiteasset\n"
            "  - Entity: 12\n"
            "    TagComponent:\n"
            "      Tag: CrateInstance\n"
            "    TransformComponent:\n"
            "      Translation: [0, 3, 0]\n"
            "      Rotation: [1, 0, 0, 0]\n"
            "      Scale: [1, 1, 1]\n"
            "    PrefabInstanceComponent:\n"
            "      SourceUUID: 9201\n"
            "      SourceAssetPath: prefabs/Crate.kiteasset\n"
            "      IsRoot: true\n"
            "  - Entity: 13\n"
            "    TagComponent:\n"
            "      Tag: EditorOnlyCollider\n"
            "    EntityStateComponent:\n"
            "      EditorOnly: true\n"
            "    TransformComponent:\n"
            "      Translation: [5, 0, 0]\n"
            "      Rotation: [1, 0, 0, 0]\n"
            "      Scale: [1, 1, 1]\n"
            "    MeshInstance3D:\n"
            "      AssetPath: meshes/EditorGizmo.kite\n"
            "    RigidBody3D:\n"
            "      MotionType: Static\n"
            "    CollisionShape3D:\n"
            "      ShapeType: Mesh\n"
            "      PhysicsMaterialPath: materials/EditorOnlyMat.kiteasset\n"
            "  - Entity: 14\n"
            "    TagComponent:\n"
            "      Tag: EditorOnlySharedMatCollider\n"
            "    EntityStateComponent:\n"
            "      EditorOnly: true\n"
            "    TransformComponent:\n"
            "      Translation: [6, 0, 0]\n"
            "      Rotation: [1, 0, 0, 0]\n"
            "      Scale: [1, 1, 1]\n"
            "    CollisionShape3D:\n"
            "      ShapeType: Box\n"
            "      PhysicsMaterialPath: materials/SharedMat.kiteasset\n");

        CookSnapshot snap;
        CookGraph graph;
        const bool ok = CookGraphBuilder::BuildFromProject(proj, snap, graph);
        CG_CHECK(ok && !graph.HasErrors(), "Physics collider graph built cleanly");
        CG_CHECK(ContainsPath(graph.ReachableRuntimeAssets, "materials/RuntimeMat.kiteasset") &&
                 ContainsPath(graph.ReachableRuntimeAssets, "materials/UuidMat.kiteasset") &&
                 ContainsPath(graph.ReachableRuntimeAssets, "materials/SharedMat.kiteasset") &&
                 ContainsPath(graph.ReachableRuntimeAssets, "shapes/ExplicitSub.kitephys") &&
                 ContainsPath(graph.ReachableRuntimeAssets, "ragdolls/Hero.kiteasset"),
                 "Runtime physics material (path+UUID), cooked shape, shared material, and ragdoll edges tracked");
        CG_CHECK(ContainsPath(graph.EditorOnlyExcludedAssets, "materials/EditorOnlyMat.kiteasset") &&
                 ContainsPath(graph.EditorOnlyExcludedAssets, "meshes/EditorGizmo.kite") &&
                 !ContainsPath(graph.ReachableRuntimeAssets, "materials/EditorOnlyMat.kiteasset") &&
                 !ContainsPath(graph.ReachableRuntimeAssets, "meshes/EditorGizmo.kite"),
                 "Exclusive EditorOnly collider assets excluded cleanly from runtime closure");

        auto hasUsage = [&](const std::string& meshNorm, const std::string& kindTag) {
            for (const auto& u : graph.RuntimePhysicsShapeUsages) {
                if (u.RawMeshRef == meshNorm && u.ShapeKindTag == kindTag) return true;
            }
            return false;
        };
        CG_CHECK(hasUsage("meshes/arenafloor.kite", "Mesh") &&
                 hasUsage("meshes/dynamiccrate.kite", "ConvexHull") &&
                 hasUsage("meshes/sharedhull.kite", "ConvexHull") &&
                 !hasUsage("meshes/editorgizmo.kite", "Mesh"),
                 "RuntimePhysicsShapeUsages captures Scene+Prefab Mesh/ConvexHull shapes and skips EditorOnly colliders");

        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();

    bool ok = true;
    ok &= TestMultiDomainClosureAndEditorOnlyPruning();
    ok &= TestTextureUsageConflictAndDescriptorResolution();
    ok &= TestGraphNegativeGuards();
    ok &= TestPhysicsColliderEdgesAndEditorOnlyPruning();

    if (!ok) {
        std::cerr << "CookGraphUnitTests FAILED\n";
        return 1;
    }
    std::cout << "CookGraphUnitTests PASSED\n";
    return 0;
}
