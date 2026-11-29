#include <Axle/SceneData.hpp>
#include <Axle/Scene.hpp>
#include <Axle/SceneDataDocument.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/SceneComponentCodec.hpp>
#include <Axle/ComponentCodec.hpp>
#include <Axle/ExtensionDocument.hpp>
#include <Axle/Entity.hpp>
#include <Axle/DataComponents.hpp>
#include <Axle/Components.hpp>
#include <Axle/PhysicsComponents.hpp>
#include <Axle/LightingComponents.hpp>
#include <Axle/CameraComponents.hpp>
#include <Axle/AudioComponents.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/UIComponents.hpp>
#include <Axle/VFXComponents.hpp>
#include <Axle/UI/UIDocument.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/Log.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>

#define CODEC_TEST_CHECK(cond, msg) \
    do { \
        if (!(cond)) { \
            std::cerr << "[FAIL] " << __FUNCTION__ << ":" << __LINE__ << " - " << msg << std::endl; \
            return false; \
        } \
    } while (0)

namespace {

    bool Near(float a, float b, float eps = 1e-4f) {
        return std::abs(a - b) <= eps;
    }

    bool NearVec3(const glm::vec3& a, const glm::vec3& b, float eps = 1e-4f) {
        return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps);
    }

    bool NearVec4(const glm::vec4& a, const glm::vec4& b, float eps = 1e-4f) {
        return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps) && Near(a.w, b.w, eps);
    }

    bool TestAllComponentsSnapshotRoundTrip() {
        Axle::RegisterRuntimeComponentCodecs();

        auto srcScene = std::make_shared<Axle::Scene>();
        auto parent = srcScene->CreateEntityWithUUID(Axle::UUID(1001), "ParentNode");
        auto child = srcScene->CreateEntityWithUUID(Axle::UUID(1002), "FullEntity");
        child.SetParent(parent, false);
        child.GetComponent<Axle::HierarchyComponent>().InheritScale = false;

        // Level 0 components
        auto& tc = child.GetComponent<Axle::TransformComponent>();
        tc.Translation = { 3.5f, -2.0f, 8.25f };
        tc.Rotation = glm::normalize(glm::quat(0.92388f, 0.0f, 0.38268f, 0.0f));
        tc.Scale = { 1.5f, 2.0f, 0.75f };

        auto& est = child.GetComponent<Axle::EntityStateComponent>();
        est.EnabledSelf = false;
        est.VisibleSelf = false;
        est.HiddenInGame = true;
        est.EditorOnly = true;

        child.GetComponent<Axle::LayerComponent>().Layer = 17;

        auto& gtc = child.AddComponent<Axle::GameplayTagComponent>();
        gtc.AddTag("Player.Hero");
        gtc.AddTag("Combat.Armed");

        auto& pcc = child.AddComponent<Axle::PlayerControllerComponent>();
        pcc.PossessedPawnUUID = Axle::UUID(1001);
        pcc.AutoPossessOnStart = false;
        pcc.PlayerIndex = 2;
        pcc.LookSensitivity = 0.42f;
        pcc.MinPitchDeg = -60.0f;
        pcc.MaxPitchDeg = 75.0f;
        pcc.ConsumeInput = false;

        auto& pic = child.AddComponent<Axle::PrefabInstanceComponent>();
        pic.SourceAssetPath = "assets/prefabs/Hero.axleasset";
        pic.SourceUUID = Axle::UUID(777001);
        pic.InstanceNodeUUID = Axle::UUID(888002);
        pic.IsRoot = true;

        // Level 3 rendering/lighting components
        auto& mc = child.AddComponent<Axle::MeshInstance3D>();
        mc.AssetPath = "assets/meshes/hero.axlemesh";
        mc.PatternMode = 2;
        mc.TileScale = 6.5f;
        mc.Color1 = { 0.1f, 0.2f, 0.3f, 0.9f };
        mc.Color2 = { 0.4f, 0.5f, 0.6f, 0.8f };

        auto& mat = child.AddComponent<Axle::MaterialComponent>();
        mat.MaterialHandle = Axle::UUID(555001);
        mat.AssetPath = "assets/materials/hero.axleasset";
        mat.UseMaterialGraph = true;
        mat.AlbedoColor = { 0.8f, 0.4f, 0.2f, 1.0f };
        mat.Roughness = 0.33f;
        mat.Metallic = 0.77f;
        mat.SheenEnabled = true;
        mat.SheenColor = { 0.9f, 0.7f, 0.5f };
        mat.SheenRoughness = 0.25f;
        mat.SubsurfaceEnabled = true;
        mat.SubsurfaceRadius = 3.5f;
        mat.AbsorptionEnabled = true;
        mat.Dispersion = 0.12f;
        mat.RenderQueue = 2450;
        Axle::ShaderPropertyInstance spFloat;
        spFloat.Desc.Name = "PulseSpeed";
        spFloat.Desc.Type = Axle::ShaderPropertyType::Float;
        spFloat.Desc.HasRange = true;
        spFloat.Desc.MinValue = 0.1f;
        spFloat.Desc.MaxValue = 10.0f;
        spFloat.FloatVal = 2.75f;
        mat.CustomProperties.push_back(spFloat);
        mat.GraphInstance.Overrides["Tint"] = Axle::MaterialValue{ Axle::MaterialValueType::Float3, { 0.2f, 0.6f, 0.9f } };

        auto& dlc = child.AddComponent<Axle::DirectionalLightComponent>();
        dlc.Color = { 0.9f, 0.85f, 0.7f };
        dlc.Intensity = 4.2f;
        dlc.ShadowQuality = 2;

        auto& plc = child.AddComponent<Axle::PointLightComponent>();
        plc.Color = { 1.0f, 0.3f, 0.1f };
        plc.Intensity = 12.5f;
        plc.Radius = 18.0f;
        plc.Falloff = 1.6f;
        plc.Shadows.CastShadows = true;
        plc.Shadows.Bias = 0.0025f;

        auto& slc = child.AddComponent<Axle::SpotLightComponent>();
        slc.Enabled = false;
        slc.Range = 42.0f;
        slc.InnerConeAngle = 12.0f;
        slc.OuterConeAngle = 28.0f;
        slc.Shadows.CastShadows = true;

        auto& rpc = child.AddComponent<Axle::ReflectionProbeComponent>();
        rpc.Shape = Axle::ProbeShape::Sphere;
        rpc.Radius = 14.0f;
        rpc.CaptureResolution = 256;
        rpc.CubemapPath = "assets/env/room.hdr";

        auto& prc = child.AddComponent<Axle::PlanarReflectionComponent>();
        prc.HalfExtents = { 9.5f, 4.5f };
        prc.ResolutionScale = 0.75f;
        prc.MaxRoughness = 0.3f;

        auto& rlc = child.AddComponent<Axle::RectLightComponent>();
        rlc.Shape = Axle::AreaLightShape::Disk;
        rlc.Width = 4.0f;
        rlc.Height = 2.5f;
        rlc.TwoSided = true;

        auto& vfc = child.AddComponent<Axle::VolumetricFogComponent>();
        vfc.Density = 0.08f;
        vfc.ScatteringAsymmetry = 0.55f;
        vfc.MaxDistance = 95.0f;

        auto& ddgi = child.AddComponent<Axle::DDGIProbeGridComponent>();
        ddgi.GridDimensions = { 8, 4, 12 };
        ddgi.GridSpacing = { 1.5f, 2.0f, 1.5f };
        ddgi.RaysPerProbe = 256;

        auto& sky = child.AddComponent<Axle::SkyboxComponent>();
        sky.Type = Axle::SkyboxType::HDRCubemap;
        sky.HDRPath = "assets/env/sky.hdr";
        sky.EnvironmentRotation = 45.0f;

        auto& cam = child.AddComponent<Axle::CameraComponent>();
        cam.Projection = Axle::CameraProjectionType::Orthographic;
        cam.FOV = 60.0f;
        cam.Primary = true;
        cam.Priority = 3;
        cam.OverridePostProcess = true;
        cam.PostProcess.OverrideBloomIntensity = true;
        cam.PostProcess.BloomIntensity = 1.45f;
        cam.PostProcess.OverrideExposure = true;
        cam.PostProcess.Exposure = 1.8f;

        auto& arm = child.AddComponent<Axle::SpringArmComponent>();
        arm.TargetLength = 7.5f;
        arm.DoCollisionTest = false;

        auto& cf = child.AddComponent<Axle::CameraFollowComponent>();
        cf.FollowTarget = Axle::UUID(1001);
        cf.LookAtTarget = Axle::UUID(1002);
        cf.OffsetInTargetSpace = true;

        auto& cs = child.AddComponent<Axle::CameraShakeComponent>();
        cs.Trauma = 0.65f;
        cs.Frequency = 22.0f;

        auto& rb = child.AddComponent<Axle::RigidBody3D>();
        rb.MotionType = Axle::BodyMotionType::Kinematic;
        rb.IsDynamic = false;
        rb.Mass = 45.0f;
        rb.GravityFactor = 0.25f;

        auto& col = child.AddComponent<Axle::CollisionShape3D>();
        col.ShapeType = Axle::CollisionShapeType::Sphere;
        col.Radius = 1.25f;
        col.Friction = 0.8f;
        col.Restitution = 0.3f;
        col.IsTrigger = true;

        // ScriptStackComponent with all 6 field maps and escaped string characters
        auto& scripts = child.AddComponent<Axle::ScriptStackComponent>();
        Axle::ScriptSlot slot;
        slot.SlotID = Axle::UUID(991122);
        slot.ScriptName = "HeroController";
        slot.Enabled = true;
        slot.ExecutionOrder = 5;
        slot.FloatFields["Speed"] = 9.5f;
        slot.IntFields["ComboMax"] = 4;
        slot.BoolFields["CanDash"] = true;
        slot.Vec3Fields["Anchor"] = { 1.0f, 2.0f, 3.0f };
        slot.StringFields["Greeting"] = "line1\n\"quoted\"\\slash";
        slot.EntityFields["Target"] = Axle::UUID(1001);
        scripts.Slots.push_back(std::move(slot));

        // Audio
        child.AddComponent<Axle::AudioListenerComponent>(false);
        auto& asc = child.AddComponent<Axle::AudioSourceComponent>("assets/audio/step.wav", false, true, 0.7f);
        asc.Attenuation = Axle::AttenuationModel::Linear;
        asc.MaxDistance = 80.0f;

        // Animation & IK & Socket
        auto& smc = child.AddComponent<Axle::SkeletalMeshComponent>();
        smc.AssetPath = "assets/chars/hero.axleasset";
        smc.SkeletonPath = "assets/chars/hero_rig.axleasset";
        smc.MaterialOverrides["body"] = "assets/materials/body.axleasset";

        auto& anim = child.AddComponent<Axle::AnimatorComponent>();
        anim.ControllerPath = "assets/anims/hero_ctrl.axleasset";
        anim.PlaybackSpeed = 1.25f;
        anim.Speed = 6.0f;
        anim.IsGrounded = false;
        anim.FloatOverrides["Speed"] = 6.0f;
        anim.IntOverrides["StateIdx"] = 2;
        anim.BoolOverrides["IsGrounded"] = false;

        auto& cc = child.AddComponent<Axle::CharacterControllerComponent>();
        cc.WalkSpeed = 4.2f;
        cc.RunSpeed = 8.4f;
        cc.Settings.Radius = 0.45f;

        auto& vfx = child.AddComponent<Axle::VFXComponent>();
        vfx.SetReference(Axle::UUID(334455), "assets/vfx/spark.axleasset");
        vfx.SeedOverride = 42;
        vfx.MaxRenderDistance = 120.0f;
        vfx.SetParameterOverride("Rate", Axle::VFXTypedValue::FromFloat(25.0f));
        vfx.SetMaterialOverride("em0", "assets/materials/spark.axleasset", 667788);

        auto& cvfx = child.AddComponent<Axle::CharacterVFXComponent>();
        cvfx.Enabled = false;
        cvfx.Config.FootstepMinSpeed = 2.1f;
        cvfx.Config.FootstepEffectPath = "assets/vfx/dust.axleasset";

        auto& bs = child.AddComponent<Axle::BoneSocketComponent>();
        bs.SocketId = "hand_r";
        bs.BoneName = "RightHand";
        bs.TargetEntityUUID = Axle::UUID(1001);
        bs.LocalPosition = { 0.1f, 0.2f, 0.3f };

        auto& ik = child.AddComponent<Axle::FootIKComponent>();
        ik.Enabled = true;
        ik.Config.PelvisBoneName = "Pelvis";
        Axle::TwoBoneIKChainConfig foot0;
        foot0.Id = "LeftFoot";
        foot0.HipBoneName = "LeftUpLeg";
        foot0.KneeBoneName = "LeftLeg";
        foot0.AnkleBoneName = "LeftFoot";
        foot0.Weight = 0.85f;
        Axle::TwoBoneIKChainConfig foot1 = foot0;
        foot1.Id = "RightFoot";
        foot1.Weight = 0.90f;
        ik.Config.Feet = { foot0, foot1 };

        auto& ui = child.AddComponent<Axle::UICanvasComponent>("assets/ui/hud.axleasset");
        ui.AssetHandle = Axle::UUID(445566);
        ui.DataSourceEntityID = Axle::UUID(1002);
        ui.RenderTargetId = "rt://hud";
        ui.SortOrder = 10;
        ui.Visible = true;

        // Capture full entity snapshot and restore into a brand new scene without resource I/O
        Axle::EntityPropertySnapshot snap;
        Axle::ComponentWriteContext wctx{ srcScene->GetRegistry(), static_cast<entt::entity>(child), nullptr, false };
        CODEC_TEST_CHECK(Axle::SceneComponentCodec::WriteEntitySnapshot(wctx, snap), "WriteEntitySnapshot failed");

        auto dstScene = std::make_shared<Axle::Scene>();
        auto dstParent = dstScene->CreateEntityWithUUID(Axle::UUID(1001), "ParentNode");
        auto dstChild = dstScene->CreateEntityWithUUID(Axle::UUID(1003), "Blank");
        std::unordered_map<Axle::UUID, entt::entity> uuidMap;
        uuidMap[Axle::UUID(1001)] = static_cast<entt::entity>(dstParent);
        uuidMap[Axle::UUID(1002)] = static_cast<entt::entity>(dstChild);

        Axle::ComponentReadContext rctx{ dstScene->GetRegistry(), static_cast<entt::entity>(dstChild), nullptr, false, &uuidMap };
        CODEC_TEST_CHECK(Axle::SceneComponentCodec::ReadEntitySnapshot(rctx, snap), "ReadEntitySnapshot failed");
        CODEC_TEST_CHECK(dstScene->GetEntityByUUID(Axle::UUID(1002)) == dstChild &&
            !dstScene->GetEntityByUUID(Axle::UUID(1003)), "Snapshot restore must reindex the entity UUID");

        CODEC_TEST_CHECK(dstChild.GetName() == "FullEntity", "Tag mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::HierarchyComponent>().Parent == static_cast<entt::entity>(dstParent), "Hierarchy parent mismatch");
        CODEC_TEST_CHECK(!dstChild.GetComponent<Axle::HierarchyComponent>().InheritScale, "InheritScale mismatch");
        CODEC_TEST_CHECK(NearVec3(dstChild.GetComponent<Axle::TransformComponent>().Translation, { 3.5f, -2.0f, 8.25f }), "Transform mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::EntityStateComponent>().EditorOnly, "EditorOnly mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::LayerComponent>().Layer == 17, "Layer mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::GameplayTagComponent>().HasTag("Player.Hero"), "GameplayTag mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::PlayerControllerComponent>().PossessedPawnUUID == Axle::UUID(1001), "PlayerController pawn mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::PrefabInstanceComponent>().SourceUUID == Axle::UUID(777001), "PrefabInstance mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::MeshInstance3D>().PatternMode == 2, "MeshInstance3D mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::MaterialComponent>().CustomProperties.size() == 1, "CustomProperties count mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::MaterialComponent>().GraphInstance.Overrides.contains("Tint"), "GraphOverride mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::PointLightComponent>().Shadows.CastShadows, "PointLight shadow mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::CameraComponent>().PostProcess.BloomIntensity == 1.45f, "Camera postprocess mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::DDGIProbeGridComponent>().GridDimensions == glm::ivec3(8, 4, 12), "DDGI GridDimensions mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::RigidBody3D>().MotionType == Axle::BodyMotionType::Kinematic, "RigidBody3D mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::CollisionShape3D>().IsTrigger, "CollisionShape3D mismatch");
        const auto* dstSlot = dstChild.GetComponent<Axle::ScriptStackComponent>().PrimarySlot();
        CODEC_TEST_CHECK(dstSlot && dstSlot->StringFields.at("Greeting") == "line1\n\"quoted\"\\slash", "Escaped StringField mismatch");
        CODEC_TEST_CHECK(dstSlot && dstSlot->EntityFields.at("Target") == Axle::UUID(1001), "EntityField mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::SkeletalMeshComponent>().MaterialOverrides.at("body") == "assets/materials/body.axleasset", "Skeletal material override mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::AnimatorComponent>().IntOverrides.at("StateIdx") == 2, "Animator IntOverride mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::VFXComponent>().EffectAsset == Axle::UUID(334455), "VFX reference mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::FootIKComponent>().Config.Feet.size() == 2, "FootIK feet count mismatch");
        CODEC_TEST_CHECK(Near(dstChild.GetComponent<Axle::FootIKComponent>().Config.Feet[0].Weight, 0.85f), "FootIK weight mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Axle::UICanvasComponent>().RenderTargetId == "rt://hud", "UICanvas mismatch");
        return true;
    }

    bool TestDiffAndApplyPatch() {
        Axle::RegisterRuntimeComponentCodecs();

        auto scene = std::make_shared<Axle::Scene>();
        auto base = scene->CreateEntityWithUUID(Axle::UUID(2001), "Base");
        base.AddComponent<Axle::PointLightComponent>();
        auto& cam = base.AddComponent<Axle::CameraComponent>();
        cam.OverridePostProcess = true;
        auto& mat = base.AddComponent<Axle::MaterialComponent>();
        mat.Roughness = 0.5f;
        auto& scripts = base.AddComponent<Axle::ScriptStackComponent>("MoveScript");
        scripts.PrimarySlot()->FloatFields["Speed"] = 5.0f;
        auto& ik = base.AddComponent<Axle::FootIKComponent>();
        Axle::TwoBoneIKChainConfig foot;
        foot.Id = "L";
        foot.Weight = 1.0f;
        ik.Config.Feet.push_back(foot);

        Axle::EntityPropertySnapshot baseSnap;
        Axle::ComponentWriteContext wctx{ scene->GetRegistry(), static_cast<entt::entity>(base), nullptr, false };
        CODEC_TEST_CHECK(Axle::SceneComponentCodec::WriteEntitySnapshot(wctx, baseSnap), "Base snapshot failed");

        // Mutate 6 targeted fields plus add AudioListenerComponent
        base.GetComponent<Axle::TransformComponent>().Translation = { 10.0f, 20.0f, 30.0f };
        base.GetComponent<Axle::PointLightComponent>().Intensity = 9.0f;
        base.GetComponent<Axle::CameraComponent>().PostProcess.BloomIntensity = 2.25f;
        base.GetComponent<Axle::MaterialComponent>().Roughness = 0.15f;
        base.GetComponent<Axle::ScriptStackComponent>().PrimarySlot()->FloatFields["Speed"] = 14.0f;
        base.GetComponent<Axle::FootIKComponent>().Config.Feet[0].Weight = 0.4f;
        base.AddComponent<Axle::AudioListenerComponent>(false);

        Axle::EntityPropertySnapshot modSnap;
        CODEC_TEST_CHECK(Axle::SceneComponentCodec::WriteEntitySnapshot(wctx, modSnap), "Modified snapshot failed");

        Axle::ComponentPatch patch;
        Axle::SceneComponentCodec::DiffEntitySnapshots(baseSnap, modSnap, patch);
        CODEC_TEST_CHECK(patch.AddedComponents.size() == 1 && patch.AddedComponents[0] == "AudioListenerComponent", "Added component diff mismatch");
        CODEC_TEST_CHECK(patch.RemovedComponents.empty(), "Expected no removed components");

        auto hasOp = [&](std::string_view comp, std::string_view path) {
            for (const auto& op : patch.PropertyOps) {
                if (op.ComponentName == comp && op.PropertyPath == path && !op.Remove) return true;
            }
            return false;
        };
        CODEC_TEST_CHECK(hasOp("TransformComponent", "Translation"), "Missing TransformComponent.Translation diff op");
        CODEC_TEST_CHECK(hasOp("PointLightComponent", "Intensity"), "Missing PointLightComponent.Intensity diff op");
        CODEC_TEST_CHECK(hasOp("CameraComponent", "PostProcess.BloomIntensity"), "Missing CameraComponent.PostProcess.BloomIntensity diff op");
        CODEC_TEST_CHECK(hasOp("MaterialComponent", "Roughness"), "Missing MaterialComponent.Roughness diff op");
        CODEC_TEST_CHECK(hasOp("ScriptStackComponent", "Slots[0].FloatFields.Speed"), "Missing ScriptStackComponent.Slots[0].FloatFields.Speed diff op");
        CODEC_TEST_CHECK(hasOp("FootIKComponent", "Feet[0].Weight"), "Missing FootIKComponent.Feet[0].Weight diff op");

        // Apply patch onto an unedited clone entity
        auto clone = scene->CreateEntityWithUUID(Axle::UUID(2002), "Clone");
        Axle::ComponentReadContext cloneCtx{ scene->GetRegistry(), static_cast<entt::entity>(clone), nullptr, false, nullptr };
        CODEC_TEST_CHECK(Axle::SceneComponentCodec::ReadEntitySnapshot(cloneCtx, baseSnap), "Seed clone snapshot failed");
        CODEC_TEST_CHECK(clone.GetUUID() == Axle::UUID(2002) &&
            scene->GetEntityByUUID(Axle::UUID(2002)) == clone, "Same-scene snapshot must preserve clone identity");
        CODEC_TEST_CHECK(Axle::SceneComponentCodec::ApplyEntityPatch(cloneCtx, patch), "ApplyEntityPatch failed");

        CODEC_TEST_CHECK(NearVec3(clone.GetComponent<Axle::TransformComponent>().Translation, { 10.0f, 20.0f, 30.0f }), "Patched Translation mismatch");
        CODEC_TEST_CHECK(Near(clone.GetComponent<Axle::PointLightComponent>().Intensity, 9.0f), "Patched Intensity mismatch");
        CODEC_TEST_CHECK(Near(clone.GetComponent<Axle::CameraComponent>().PostProcess.BloomIntensity, 2.25f), "Patched BloomIntensity mismatch");
        CODEC_TEST_CHECK(Near(clone.GetComponent<Axle::MaterialComponent>().Roughness, 0.15f), "Patched Roughness mismatch");
        CODEC_TEST_CHECK(Near(clone.GetComponent<Axle::ScriptStackComponent>().PrimarySlot()->FloatFields.at("Speed"), 14.0f), "Patched Speed mismatch");
        CODEC_TEST_CHECK(Near(clone.GetComponent<Axle::FootIKComponent>().Config.Feet[0].Weight, 0.4f), "Patched FootIK Weight mismatch");
        CODEC_TEST_CHECK(clone.HasComponent<Axle::AudioListenerComponent>() && !clone.GetComponent<Axle::AudioListenerComponent>().Active, "Patched AudioListener mismatch");
        return true;
    }

    bool TestZeroDiskIOOnSnapshotAndSerializeToString() {
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto tempDir = std::filesystem::temp_directory_path() / ("axle_codec_zerodisk_" + stamp);
        std::filesystem::create_directories(tempDir / "ui");
        const auto docPath = tempDir / "ui" / "dirty_hud.axleasset";

        {
            auto scene = std::make_shared<Axle::Scene>();
            auto entity = scene->CreateEntityWithUUID(Axle::UUID(3001), "CanvasHost");
            auto& uic = entity.AddComponent<Axle::UICanvasComponent>("assets/ui/dirty_hud.axleasset");
            uic.Document = std::make_shared<Axle::UIDocument>();
            uic.Document->SetFilePath(docPath.string());
            uic.Document->SetDirty(true);

            Axle::EntityPropertySnapshot snap;
            Axle::ComponentWriteContext wctx{ scene->GetRegistry(), static_cast<entt::entity>(entity), nullptr, false };
            CODEC_TEST_CHECK(Axle::SceneComponentCodec::WriteEntitySnapshot(wctx, snap), "Snapshot with dirty UIDocument failed");

            Axle::SceneSerializer serializer(scene.get());
            const std::string yaml = serializer.SerializeToString();
            CODEC_TEST_CHECK(yaml.find("UICanvasComponent:") != std::string::npos, "SerializeToString omitted UICanvasComponent");
        }

        CODEC_TEST_CHECK(!std::filesystem::exists(docPath), "SerializeToString / WriteEntitySnapshot must NOT write Canvas documents to disk");
        std::filesystem::remove_all(tempDir);
        return true;
    }

    bool TestYamlRoundTripPluginsAndFailureGuards() {
        Axle::RegisterRuntimeComponentCodecs();

        // 1. Legacy RigidBody3D with embedded shape fields + Plugin ExtensionDocument + Passive section + Inline VFX
        auto src = std::make_shared<Axle::Scene>();
        auto e = src->CreateEntityWithUUID(Axle::UUID(4001), "LegacyAndInline");
        e.AddComponent<Axle::TagComponent>("LegacyCarrier");
        auto& policy = e.AddComponent<Axle::SimulationPolicyComponent>();
        policy.OptIn = true;
        policy.PinnedFullRate = true;
        policy.AllowThrottle = false;
        policy.AllowDormancy = true;
        policy.AllowPhysicsDetachment = true;
        policy.InterestPoint = true;
        policy.TierOverride = Axle::SimulationTierOverride::Far;
        policy.MaxDeferralTicks = 17;
        policy.Priority = -42;

        auto& vfx = e.AddComponent<Axle::VFXComponent>();
        vfx.BindingMode = Axle::VFXBindingMode::Inline;
        vfx.InlineDefinition.Name = "InlineSmoke";

        src->StorePassiveSection(e, "VehicleCustomSection", { "      GearCount: 6" });

        Axle::SceneSerializer writer(src.get());
        std::string yaml = writer.SerializeToString();
        CODEC_TEST_CHECK(!yaml.empty(), "SerializeToString failed");

        // Append an AxlePlugin_ ExtensionDocument + a legacy RigidBody3D-with-inline-shape entity
        const std::string pluginSection =
            "  - Entity: 4002\n"
            "    TagComponent:\n"
            "      Tag: LegacyShapeAndPlugin\n"
            "    RigidBody3D:\n"
            "      MotionType: Dynamic\n"
            "      Mass: 12.0\n"
            "      ShapeType: Sphere\n"
            "      Radius: 2.5\n"
            "      Friction: 0.75\n"
            "    AxlePlugin_746573742f657874:\n"
            "      Schema: 1\n"
            "      Required: false\n"
            "      EntityReferences: false\n"
            "      Payload: 68656c6c6f\n";
        yaml += pluginSection;

        auto dst = std::make_shared<Axle::Scene>();
        Axle::SceneSerializer reader(dst.get());
        CODEC_TEST_CHECK(reader.DeserializeFromString(yaml), "DeserializeFromString with inline VFX, legacy shape, and plugin section failed");

        auto dstE1 = dst->GetEntityByUUID(Axle::UUID(4001));
        CODEC_TEST_CHECK(dstE1 && dstE1.HasComponent<Axle::VFXComponent>(), "Inline VFX missing after YAML round-trip");
        CODEC_TEST_CHECK(dstE1.GetComponent<Axle::VFXComponent>().InlineDefinition.Name == "InlineSmoke", "Inline VFX name mismatch");
        CODEC_TEST_CHECK(dstE1.HasComponent<Axle::SimulationPolicyComponent>() &&
            dstE1.GetComponent<Axle::SimulationPolicyComponent>() == policy,
            "Canonical scene YAML round-trips all authored simulation policy fields");
        CODEC_TEST_CHECK(dst->HasPassiveSections(dstE1), "Passive section lost");

        auto dstE2 = dst->GetEntityByUUID(Axle::UUID(4002));
        CODEC_TEST_CHECK(dstE2 && dstE2.HasComponent<Axle::RigidBody3D>() && dstE2.HasComponent<Axle::CollisionShape3D>(),
            "Legacy RigidBody3D inline shape failed to populate CollisionShape3D");
        CODEC_TEST_CHECK(dstE2.GetComponent<Axle::CollisionShape3D>().ShapeType == Axle::CollisionShapeType::Sphere,
            "Legacy inline shape type mismatch");
        CODEC_TEST_CHECK(Near(dstE2.GetComponent<Axle::CollisionShape3D>().Radius, 2.5f),
            "Legacy inline shape radius mismatch");

        // 2. Unclosed VFX inline block must be rejected cleanly
        const std::string badVfxYaml =
            "Scene: Broken\n"
            "Entities:\n"
            "  - Entity: 5001\n"
            "    VFXComponent:\n"
            "      BindingMode: Inline\n"
            "      InlineEffectBegin:\n"
            "        ParticleEmitter {\n";
        Axle::SceneSerializer badReader(dst.get());
        CODEC_TEST_CHECK(!badReader.DeserializeFromString(badVfxYaml), "Unclosed VFX InlineEffectBegin must fail deserialization");

        return true;
    }

} // namespace

int main() {
    Axle::Log::Init();
    Axle::JobSystem::Init(2);

    bool ok = true;
    ok &= TestAllComponentsSnapshotRoundTrip();
    ok &= TestDiffAndApplyPatch();
    ok &= TestZeroDiskIOOnSnapshotAndSerializeToString();
    ok &= TestYamlRoundTripPluginsAndFailureGuards();

    Axle::JobSystem::Shutdown();
    if (!ok) return 1;
    std::cout << "[PASS] SceneCodecUnitTests (100%)" << std::endl;
    return 0;
}
