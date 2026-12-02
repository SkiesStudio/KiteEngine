#include <Kite/SceneData.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/ExtensionDocument.hpp>
#include <Kite/Entity.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Components.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/UIComponents.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/UI/UIDocument.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>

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
        Kite::RegisterRuntimeComponentCodecs();

        auto srcScene = std::make_shared<Kite::Scene>();
        auto parent = srcScene->CreateEntityWithUUID(Kite::UUID(1001), "ParentNode");
        auto child = srcScene->CreateEntityWithUUID(Kite::UUID(1002), "FullEntity");
        child.SetParent(parent, false);
        child.GetComponent<Kite::HierarchyComponent>().InheritScale = false;

        // Level 0 components
        auto& tc = child.GetComponent<Kite::TransformComponent>();
        tc.Translation = { 3.5f, -2.0f, 8.25f };
        tc.Rotation = glm::normalize(glm::quat(0.92388f, 0.0f, 0.38268f, 0.0f));
        tc.Scale = { 1.5f, 2.0f, 0.75f };

        auto& est = child.GetComponent<Kite::EntityStateComponent>();
        est.EnabledSelf = false;
        est.VisibleSelf = false;
        est.HiddenInGame = true;
        est.EditorOnly = true;

        child.GetComponent<Kite::LayerComponent>().Layer = 17;

        auto& gtc = child.AddComponent<Kite::GameplayTagComponent>();
        gtc.AddTag("Player.Hero");
        gtc.AddTag("Combat.Armed");

        auto& pcc = child.AddComponent<Kite::PlayerControllerComponent>();
        pcc.PossessedPawnUUID = Kite::UUID(1001);
        pcc.AutoPossessOnStart = false;
        pcc.PlayerIndex = 2;
        pcc.LookSensitivity = 0.42f;
        pcc.MinPitchDeg = -60.0f;
        pcc.MaxPitchDeg = 75.0f;
        pcc.ConsumeInput = false;

        auto& pic = child.AddComponent<Kite::PrefabInstanceComponent>();
        pic.SourceAssetPath = "assets/prefabs/Hero.kiteasset";
        pic.SourceUUID = Kite::UUID(777001);
        pic.InstanceNodeUUID = Kite::UUID(888002);
        pic.IsRoot = true;

        // Level 3 rendering/lighting components
        auto& mc = child.AddComponent<Kite::MeshInstance3D>();
        mc.AssetPath = "assets/meshes/hero.kitemesh";
        mc.PatternMode = 2;
        mc.TileScale = 6.5f;
        mc.Color1 = { 0.1f, 0.2f, 0.3f, 0.9f };
        mc.Color2 = { 0.4f, 0.5f, 0.6f, 0.8f };
        mc.ReceiveDecals = false;
        mc.DecalReceiverMask = 0x05u;

        auto& mat = child.AddComponent<Kite::MaterialComponent>();
        mat.MaterialHandle = Kite::UUID(555001);
        mat.AssetPath = "assets/materials/hero.kiteasset";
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
        Kite::ShaderPropertyInstance spFloat;
        spFloat.Desc.Name = "PulseSpeed";
        spFloat.Desc.Type = Kite::ShaderPropertyType::Float;
        spFloat.Desc.HasRange = true;
        spFloat.Desc.MinValue = 0.1f;
        spFloat.Desc.MaxValue = 10.0f;
        spFloat.FloatVal = 2.75f;
        mat.CustomProperties.push_back(spFloat);
        mat.GraphInstance.Overrides["Tint"] = Kite::MaterialValue{ Kite::MaterialValueType::Float3, { 0.2f, 0.6f, 0.9f } };

        auto& dlc = child.AddComponent<Kite::DirectionalLightComponent>();
        dlc.Color = { 0.9f, 0.85f, 0.7f };
        dlc.Intensity = 4.2f;
        dlc.ShadowQuality = 2;

        auto& plc = child.AddComponent<Kite::PointLightComponent>();
        plc.Color = { 1.0f, 0.3f, 0.1f };
        plc.Intensity = 12.5f;
        plc.Radius = 18.0f;
        plc.Falloff = 1.6f;
        plc.Shadows.CastShadows = true;
        plc.Shadows.Bias = 0.0025f;

        auto& slc = child.AddComponent<Kite::SpotLightComponent>();
        slc.Enabled = false;
        slc.Range = 42.0f;
        slc.InnerConeAngle = 12.0f;
        slc.OuterConeAngle = 28.0f;
        slc.Shadows.CastShadows = true;

        auto& rpc = child.AddComponent<Kite::ReflectionProbeComponent>();
        rpc.Shape = Kite::ProbeShape::Sphere;
        rpc.Radius = 14.0f;
        rpc.CaptureResolution = 256;
        rpc.CubemapPath = "assets/env/room.hdr";
        rpc.StorageMode = Kite::ReflectionProbeStorageMode::Octahedral;

        auto& dvc = child.AddComponent<Kite::DecalVolumeComponent>();
        dvc.Enabled = true;
        dvc.MaterialHandle = Kite::UUID(445566);
        dvc.MaterialPath = "assets/materials/scorch.kiteasset";
        dvc.BoxExtents = { 2.5f, 1.25f, 3.0f };
        dvc.Priority = 7;
        dvc.SortOrder = -12;
        dvc.LayerMask = 0x0Au;
        dvc.ChannelMask = Kite::DecalChannelMask::BaseColor | Kite::DecalChannelMask::Roughness;
        dvc.NormalBlendMode = Kite::DecalNormalBlendMode::LinearBlend;
        dvc.FadeDistance = 64.0f;
        dvc.FadeRange = 8.0f;
        dvc.AngleFadeStart = 0.1f;
        dvc.AngleFadeEnd = 0.4f;
        dvc.TintColor = { 0.9f, 0.7f, 0.5f, 0.85f };
        dvc.Opacity = 0.75f;
        dvc.RoughnessOverride = 0.22f;
        dvc.MetallicOverride = 0.85f;
        dvc.NormalStrength = 1.5f;
        dvc.UVScale = { 2.0f, 3.0f };
        dvc.UVOffset = { 0.25f, -0.5f };
        dvc.AffectStaticMeshes = true;
        dvc.AffectSkeletalMeshes = false;
        dvc.EditorOnly = true;

        auto& prc = child.AddComponent<Kite::PlanarReflectionComponent>();
        prc.HalfExtents = { 9.5f, 4.5f };
        prc.ResolutionScale = 0.75f;
        prc.MaxRoughness = 0.3f;

        auto& rlc = child.AddComponent<Kite::RectLightComponent>();
        rlc.Shape = Kite::AreaLightShape::Disk;
        rlc.Width = 4.0f;
        rlc.Height = 2.5f;
        rlc.TwoSided = true;

        auto& vfc = child.AddComponent<Kite::VolumetricFogComponent>();
        vfc.Density = 0.08f;
        vfc.ScatteringAsymmetry = 0.55f;
        vfc.MaxDistance = 95.0f;

        auto& ddgi = child.AddComponent<Kite::DDGIProbeGridComponent>();
        ddgi.GridDimensions = { 8, 4, 12 };
        ddgi.GridSpacing = { 1.5f, 2.0f, 1.5f };
        ddgi.RaysPerProbe = 256;

        auto& sky = child.AddComponent<Kite::SkyboxComponent>();
        sky.Type = Kite::SkyboxType::HDRCubemap;
        sky.HDRPath = "assets/env/sky.hdr";
        sky.EnvironmentRotation = 45.0f;

        auto& cam = child.AddComponent<Kite::CameraComponent>();
        cam.Projection = Kite::CameraProjectionType::Orthographic;
        cam.FOV = 60.0f;
        cam.Primary = true;
        cam.Priority = 3;
        cam.OverridePostProcess = true;
        cam.PostProcess.OverrideBloomIntensity = true;
        cam.PostProcess.BloomIntensity = 1.45f;
        cam.PostProcess.OverrideExposure = true;
        cam.PostProcess.Exposure = 1.8f;

        auto& arm = child.AddComponent<Kite::SpringArmComponent>();
        arm.TargetLength = 7.5f;
        arm.DoCollisionTest = false;

        auto& cf = child.AddComponent<Kite::CameraFollowComponent>();
        cf.FollowTarget = Kite::UUID(1001);
        cf.LookAtTarget = Kite::UUID(1002);
        cf.OffsetInTargetSpace = true;

        auto& cs = child.AddComponent<Kite::CameraShakeComponent>();
        cs.Trauma = 0.65f;
        cs.Frequency = 22.0f;

        auto& rb = child.AddComponent<Kite::RigidBody3D>();
        rb.MotionType = Kite::BodyMotionType::Kinematic;
        rb.IsDynamic = false;
        rb.Mass = 45.0f;
        rb.AutoMassFromDensity = true;
        rb.GravityFactor = 0.25f;

        auto& col = child.AddComponent<Kite::CollisionShape3D>();
        col.ShapeType = Kite::CollisionShapeType::Capsule;
        col.Radius = 1.25f;
        col.HalfHeight = 1.75f;
        col.CapsuleAxis = 2;
        col.Offset = { 0.25f, -0.5f, 0.75f };
        col.Rotation = glm::normalize(glm::angleAxis(glm::radians(35.0f), glm::vec3(0.0f, 1.0f, 0.0f)));
        col.Friction = 0.8f;
        col.Restitution = 0.3f;
        col.Density = 2400.0f;
        col.FrictionCombine = Kite::PhysicsCombineMode::Max;
        col.RestitutionCombine = Kite::PhysicsCombineMode::Min;
        col.SurfaceTag = "MetalHull";
        col.PhysicsMaterialPath = "assets/physics/metal.kiteasset";
        col.PhysicsMaterialAsset = Kite::UUID(555666ULL);
        col.CookedShapePath = "cooked/hull_555666.kitephys";
        col.IsTrigger = true;
        col.AutoFitToMesh = true;

        // ScriptStackComponent with all 6 field maps and escaped string characters
        auto& scripts = child.AddComponent<Kite::ScriptStackComponent>();
        Kite::ScriptSlot slot;
        slot.SlotID = Kite::UUID(991122);
        slot.ScriptName = "HeroController";
        slot.Enabled = true;
        slot.ExecutionOrder = 5;
        slot.FloatFields["Speed"] = 9.5f;
        slot.IntFields["ComboMax"] = 4;
        slot.BoolFields["CanDash"] = true;
        slot.Vec3Fields["Anchor"] = { 1.0f, 2.0f, 3.0f };
        slot.StringFields["Greeting"] = "line1\n\"quoted\"\\slash";
        slot.EntityFields["Target"] = Kite::UUID(1001);
        scripts.Slots.push_back(std::move(slot));

        // Audio
        auto& cc3d = child.AddComponent<Kite::CompoundCollider3D>();
        cc3d.AllowRuntimeShapeMutation = true;
        {
            Kite::CompoundSubShapeEntry e0;
            e0.ShapeType = Kite::CollisionShapeType::Box;
            e0.HalfExtent = { 0.8f, 0.2f, 0.4f };
            e0.Offset = { 1.0f, 0.0f, 0.0f };
            e0.Rotation = glm::normalize(glm::angleAxis(glm::radians(25.0f), glm::vec3(0.0f, 0.0f, 1.0f)));
            e0.Density = 3200.0f;
            e0.SurfaceTag = "Alloy";
            e0.SubShapeTag = "WingArm";
            e0.IsTrigger = false;
            cc3d.SubShapes.push_back(e0);

            Kite::CompoundSubShapeEntry e1;
            e1.ShapeType = Kite::CollisionShapeType::Capsule;
            e1.Radius = 0.25f;
            e1.HalfHeight = 0.6f;
            e1.CapsuleAxis = 0;
            e1.Offset = { -0.5f, 0.5f, 0.0f };
            e1.SurfaceTag = "SensorPad";
            e1.SubShapeTag = "TriggerZone";
            e1.IsTrigger = true;
            cc3d.SubShapes.push_back(e1);
        }

        child.AddComponent<Kite::AudioListenerComponent>(false);
        auto& asc = child.AddComponent<Kite::AudioSourceComponent>("assets/audio/step.wav", false, true, 0.7f);
        asc.Attenuation = Kite::AttenuationModel::Linear;
        asc.MaxDistance = 80.0f;

        // Animation & IK & Socket
        auto& smc = child.AddComponent<Kite::SkeletalMeshComponent>();
        smc.AssetPath = "assets/chars/hero.kiteasset";
        smc.SkeletonPath = "assets/chars/hero_rig.kiteasset";
        smc.ReceiveDecals = false;
        smc.DecalReceiverMask = 0x0Cu;
        smc.MaterialOverrides["body"] = "assets/materials/body.kiteasset";

        auto& anim = child.AddComponent<Kite::AnimatorComponent>();
        anim.ControllerPath = "assets/anims/hero_ctrl.kiteasset";
        anim.PlaybackSpeed = 1.25f;
        anim.Speed = 6.0f;
        anim.IsGrounded = false;
        anim.FloatOverrides["Speed"] = 6.0f;
        anim.IntOverrides["StateIdx"] = 2;
        anim.BoolOverrides["IsGrounded"] = false;

        auto& cc = child.AddComponent<Kite::CharacterControllerComponent>();
        cc.WalkSpeed = 4.2f;
        cc.RunSpeed = 8.4f;
        cc.Settings.Radius = 0.45f;

        auto& vfx = child.AddComponent<Kite::VFXComponent>();
        vfx.SetReference(Kite::UUID(334455), "assets/vfx/spark.kiteasset");
        vfx.SeedOverride = 42;
        vfx.MaxRenderDistance = 120.0f;
        vfx.SetParameterOverride("Rate", Kite::VFXTypedValue::FromFloat(25.0f));
        vfx.SetMaterialOverride("em0", "assets/materials/spark.kiteasset", 667788);

        auto& cvfx = child.AddComponent<Kite::CharacterVFXComponent>();
        cvfx.Enabled = false;
        cvfx.Config.FootstepMinSpeed = 2.1f;
        cvfx.Config.FootstepEffectPath = "assets/vfx/dust.kiteasset";

        auto& bs = child.AddComponent<Kite::BoneSocketComponent>();
        bs.SocketId = "hand_r";
        bs.BoneName = "RightHand";
        bs.TargetEntityUUID = Kite::UUID(1001);
        bs.LocalPosition = { 0.1f, 0.2f, 0.3f };

        auto& ik = child.AddComponent<Kite::FootIKComponent>();
        ik.Enabled = true;
        ik.Config.PelvisBoneName = "Pelvis";
        Kite::TwoBoneIKChainConfig foot0;
        foot0.Id = "LeftFoot";
        foot0.HipBoneName = "LeftUpLeg";
        foot0.KneeBoneName = "LeftLeg";
        foot0.AnkleBoneName = "LeftFoot";
        foot0.Weight = 0.85f;
        Kite::TwoBoneIKChainConfig foot1 = foot0;
        foot1.Id = "RightFoot";
        foot1.Weight = 0.90f;
        ik.Config.Feet = { foot0, foot1 };

        auto& ui = child.AddComponent<Kite::UICanvasComponent>("assets/ui/hud.kiteasset");
        ui.AssetHandle = Kite::UUID(445566);
        ui.DataSourceEntityID = Kite::UUID(1002);
        ui.RenderTargetId = "rt://hud";
        ui.SortOrder = 10;
        ui.Visible = true;

        // Capture full entity snapshot and restore into a brand new scene without resource I/O
        Kite::EntityPropertySnapshot snap;
        Kite::ComponentWriteContext wctx{ srcScene->GetRegistry(), static_cast<entt::entity>(child), nullptr, false };
        CODEC_TEST_CHECK(Kite::SceneComponentCodec::WriteEntitySnapshot(wctx, snap), "WriteEntitySnapshot failed");

        auto dstScene = std::make_shared<Kite::Scene>();
        auto dstParent = dstScene->CreateEntityWithUUID(Kite::UUID(1001), "ParentNode");
        auto dstChild = dstScene->CreateEntityWithUUID(Kite::UUID(1003), "Blank");
        std::unordered_map<Kite::UUID, entt::entity> uuidMap;
        uuidMap[Kite::UUID(1001)] = static_cast<entt::entity>(dstParent);
        uuidMap[Kite::UUID(1002)] = static_cast<entt::entity>(dstChild);

        Kite::ComponentReadContext rctx{ dstScene->GetRegistry(), static_cast<entt::entity>(dstChild), nullptr, false, &uuidMap };
        CODEC_TEST_CHECK(Kite::SceneComponentCodec::ReadEntitySnapshot(rctx, snap), "ReadEntitySnapshot failed");
        CODEC_TEST_CHECK(dstScene->GetEntityByUUID(Kite::UUID(1002)) == dstChild &&
            !dstScene->GetEntityByUUID(Kite::UUID(1003)), "Snapshot restore must reindex the entity UUID");

        CODEC_TEST_CHECK(dstChild.GetName() == "FullEntity", "Tag mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::HierarchyComponent>().Parent == static_cast<entt::entity>(dstParent), "Hierarchy parent mismatch");
        CODEC_TEST_CHECK(!dstChild.GetComponent<Kite::HierarchyComponent>().InheritScale, "InheritScale mismatch");
        CODEC_TEST_CHECK(NearVec3(dstChild.GetComponent<Kite::TransformComponent>().Translation, { 3.5f, -2.0f, 8.25f }), "Transform mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::EntityStateComponent>().EditorOnly, "EditorOnly mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::LayerComponent>().Layer == 17, "Layer mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::GameplayTagComponent>().HasTag("Player.Hero"), "GameplayTag mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::PlayerControllerComponent>().PossessedPawnUUID == Kite::UUID(1001), "PlayerController pawn mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::PrefabInstanceComponent>().SourceUUID == Kite::UUID(777001), "PrefabInstance mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::MeshInstance3D>().PatternMode == 2 &&
            !dstChild.GetComponent<Kite::MeshInstance3D>().ReceiveDecals &&
            dstChild.GetComponent<Kite::MeshInstance3D>().DecalReceiverMask == 0x05u,
            "MeshInstance3D mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::ReflectionProbeComponent>().StorageMode == Kite::ReflectionProbeStorageMode::Octahedral,
            "ReflectionProbeComponent StorageMode mismatch");
        CODEC_TEST_CHECK(dstChild.HasComponent<Kite::DecalVolumeComponent>() &&
            dstChild.GetComponent<Kite::DecalVolumeComponent>().AuthoredEquals(dvc),
            "DecalVolumeComponent snapshot round-trip mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::MaterialComponent>().CustomProperties.size() == 1, "CustomProperties count mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::MaterialComponent>().GraphInstance.Overrides.contains("Tint"), "GraphOverride mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::PointLightComponent>().Shadows.CastShadows, "PointLight shadow mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::CameraComponent>().PostProcess.BloomIntensity == 1.45f, "Camera postprocess mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::DDGIProbeGridComponent>().GridDimensions == glm::ivec3(8, 4, 12), "DDGI GridDimensions mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::RigidBody3D>().MotionType == Kite::BodyMotionType::Kinematic, "RigidBody3D mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::RigidBody3D>().AutoMassFromDensity, "RigidBody3D AutoMassFromDensity mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::CollisionShape3D>().IsTrigger, "CollisionShape3D mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::CollisionShape3D>().ShapeType == Kite::CollisionShapeType::Capsule, "CollisionShape3D ShapeType Capsule mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::CollisionShape3D>().CapsuleAxis == 2, "CollisionShape3D CapsuleAxis mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::CollisionShape3D>().AutoFitToMesh, "CollisionShape3D AutoFitToMesh mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::CollisionShape3D>().CookedShapePath == "cooked/hull_555666.kitephys", "CollisionShape3D CookedShapePath mismatch");
        CODEC_TEST_CHECK(Near(dstChild.GetComponent<Kite::CollisionShape3D>().Density, 2400.0f), "CollisionShape3D Density mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::CollisionShape3D>().FrictionCombine == Kite::PhysicsCombineMode::Max, "CollisionShape3D FrictionCombine mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::CollisionShape3D>().RestitutionCombine == Kite::PhysicsCombineMode::Min, "CollisionShape3D RestitutionCombine mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::CollisionShape3D>().SurfaceTag == "MetalHull", "CollisionShape3D SurfaceTag mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::CollisionShape3D>().PhysicsMaterialPath == "assets/physics/metal.kiteasset", "CollisionShape3D PhysicsMaterialPath mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::CollisionShape3D>().PhysicsMaterialAsset == Kite::UUID(555666ULL), "CollisionShape3D PhysicsMaterialAsset mismatch");
        CODEC_TEST_CHECK(NearVec3(dstChild.GetComponent<Kite::CollisionShape3D>().Offset, { 0.25f, -0.5f, 0.75f }), "CollisionShape3D Offset mismatch");
        {
            const glm::quat expectedRot = glm::normalize(glm::angleAxis(glm::radians(35.0f), glm::vec3(0.0f, 1.0f, 0.0f)));
            const glm::quat actualRot = dstChild.GetComponent<Kite::CollisionShape3D>().Rotation;
            CODEC_TEST_CHECK(std::abs(glm::dot(expectedRot, actualRot)) > 0.9999f, "CollisionShape3D Rotation snapshot mismatch");
        }
        const auto* dstSlot = dstChild.GetComponent<Kite::ScriptStackComponent>().PrimarySlot();
        CODEC_TEST_CHECK(dstSlot && dstSlot->StringFields.at("Greeting") == "line1\n\"quoted\"\\slash", "Escaped StringField mismatch");
        CODEC_TEST_CHECK(dstSlot && dstSlot->EntityFields.at("Target") == Kite::UUID(1001), "EntityField mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::SkeletalMeshComponent>().MaterialOverrides.at("body") == "assets/materials/body.kiteasset" &&
            !dstChild.GetComponent<Kite::SkeletalMeshComponent>().ReceiveDecals &&
            dstChild.GetComponent<Kite::SkeletalMeshComponent>().DecalReceiverMask == 0x0Cu,
            "Skeletal material/decal receiver mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::AnimatorComponent>().IntOverrides.at("StateIdx") == 2, "Animator IntOverride mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::VFXComponent>().EffectAsset == Kite::UUID(334455), "VFX reference mismatch");
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::FootIKComponent>().Config.Feet.size() == 2, "FootIK feet count mismatch");
        CODEC_TEST_CHECK(Near(dstChild.GetComponent<Kite::FootIKComponent>().Config.Feet[0].Weight, 0.85f), "FootIK weight mismatch");
        CODEC_TEST_CHECK(dstChild.HasComponent<Kite::CompoundCollider3D>(), "CompoundCollider3D missing in snapshot round-trip");
        {
            const auto& dstCC = dstChild.GetComponent<Kite::CompoundCollider3D>();
            CODEC_TEST_CHECK(dstCC.AllowRuntimeShapeMutation, "CompoundCollider3D AllowRuntimeShapeMutation mismatch");
            CODEC_TEST_CHECK(dstCC.SubShapes.size() == 2, "CompoundCollider3D SubShapes size mismatch");
            CODEC_TEST_CHECK(dstCC.SubShapes[0].ShapeType == Kite::CollisionShapeType::Box &&
                NearVec3(dstCC.SubShapes[0].HalfExtent, { 0.8f, 0.2f, 0.4f }) &&
                NearVec3(dstCC.SubShapes[0].Offset, { 1.0f, 0.0f, 0.0f }) &&
                Near(dstCC.SubShapes[0].Density, 3200.0f) &&
                dstCC.SubShapes[0].SurfaceTag == "Alloy" &&
                dstCC.SubShapes[0].SubShapeTag == "WingArm" &&
                !dstCC.SubShapes[0].IsTrigger,
                "CompoundCollider3D subshape 0 mismatch");
            CODEC_TEST_CHECK(dstCC.SubShapes[1].ShapeType == Kite::CollisionShapeType::Capsule &&
                dstCC.SubShapes[1].CapsuleAxis == 0 &&
                Near(dstCC.SubShapes[1].Radius, 0.25f) &&
                Near(dstCC.SubShapes[1].HalfHeight, 0.6f) &&
                dstCC.SubShapes[1].SurfaceTag == "SensorPad" &&
                dstCC.SubShapes[1].SubShapeTag == "TriggerZone" &&
                dstCC.SubShapes[1].IsTrigger,
                "CompoundCollider3D subshape 1 mismatch");
        }
        CODEC_TEST_CHECK(dstChild.GetComponent<Kite::UICanvasComponent>().RenderTargetId == "rt://hud", "UICanvas mismatch");
        return true;
    }

    bool TestDiffAndApplyPatch() {
        Kite::RegisterRuntimeComponentCodecs();

        auto scene = std::make_shared<Kite::Scene>();
        auto base = scene->CreateEntityWithUUID(Kite::UUID(2001), "Base");
        base.AddComponent<Kite::PointLightComponent>();
        auto& cam = base.AddComponent<Kite::CameraComponent>();
        cam.OverridePostProcess = true;
        auto& mat = base.AddComponent<Kite::MaterialComponent>();
        mat.Roughness = 0.5f;
        auto& scripts = base.AddComponent<Kite::ScriptStackComponent>("MoveScript");
        scripts.PrimarySlot()->FloatFields["Speed"] = 5.0f;
        auto& ik = base.AddComponent<Kite::FootIKComponent>();
        Kite::TwoBoneIKChainConfig foot;
        foot.Id = "L";
        foot.Weight = 1.0f;
        ik.Config.Feet.push_back(foot);

        Kite::EntityPropertySnapshot baseSnap;
        Kite::ComponentWriteContext wctx{ scene->GetRegistry(), static_cast<entt::entity>(base), nullptr, false };
        CODEC_TEST_CHECK(Kite::SceneComponentCodec::WriteEntitySnapshot(wctx, baseSnap), "Base snapshot failed");

        // Mutate 6 targeted fields plus add AudioListenerComponent
        base.GetComponent<Kite::TransformComponent>().Translation = { 10.0f, 20.0f, 30.0f };
        base.GetComponent<Kite::PointLightComponent>().Intensity = 9.0f;
        base.GetComponent<Kite::CameraComponent>().PostProcess.BloomIntensity = 2.25f;
        base.GetComponent<Kite::MaterialComponent>().Roughness = 0.15f;
        base.GetComponent<Kite::ScriptStackComponent>().PrimarySlot()->FloatFields["Speed"] = 14.0f;
        base.GetComponent<Kite::FootIKComponent>().Config.Feet[0].Weight = 0.4f;
        base.AddComponent<Kite::AudioListenerComponent>(false);

        Kite::EntityPropertySnapshot modSnap;
        CODEC_TEST_CHECK(Kite::SceneComponentCodec::WriteEntitySnapshot(wctx, modSnap), "Modified snapshot failed");

        Kite::ComponentPatch patch;
        Kite::SceneComponentCodec::DiffEntitySnapshots(baseSnap, modSnap, patch);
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
        auto clone = scene->CreateEntityWithUUID(Kite::UUID(2002), "Clone");
        Kite::ComponentReadContext cloneCtx{ scene->GetRegistry(), static_cast<entt::entity>(clone), nullptr, false, nullptr };
        CODEC_TEST_CHECK(Kite::SceneComponentCodec::ReadEntitySnapshot(cloneCtx, baseSnap), "Seed clone snapshot failed");
        CODEC_TEST_CHECK(clone.GetUUID() == Kite::UUID(2002) &&
            scene->GetEntityByUUID(Kite::UUID(2002)) == clone, "Same-scene snapshot must preserve clone identity");
        CODEC_TEST_CHECK(Kite::SceneComponentCodec::ApplyEntityPatch(cloneCtx, patch), "ApplyEntityPatch failed");

        CODEC_TEST_CHECK(NearVec3(clone.GetComponent<Kite::TransformComponent>().Translation, { 10.0f, 20.0f, 30.0f }), "Patched Translation mismatch");
        CODEC_TEST_CHECK(Near(clone.GetComponent<Kite::PointLightComponent>().Intensity, 9.0f), "Patched Intensity mismatch");
        CODEC_TEST_CHECK(Near(clone.GetComponent<Kite::CameraComponent>().PostProcess.BloomIntensity, 2.25f), "Patched BloomIntensity mismatch");
        CODEC_TEST_CHECK(Near(clone.GetComponent<Kite::MaterialComponent>().Roughness, 0.15f), "Patched Roughness mismatch");
        CODEC_TEST_CHECK(Near(clone.GetComponent<Kite::ScriptStackComponent>().PrimarySlot()->FloatFields.at("Speed"), 14.0f), "Patched Speed mismatch");
        CODEC_TEST_CHECK(Near(clone.GetComponent<Kite::FootIKComponent>().Config.Feet[0].Weight, 0.4f), "Patched FootIK Weight mismatch");
        CODEC_TEST_CHECK(clone.HasComponent<Kite::AudioListenerComponent>() && !clone.GetComponent<Kite::AudioListenerComponent>().Active, "Patched AudioListener mismatch");
        return true;
    }

    bool TestZeroDiskIOOnSnapshotAndSerializeToString() {
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto tempDir = std::filesystem::temp_directory_path() / ("kite_codec_zerodisk_" + stamp);
        std::filesystem::create_directories(tempDir / "ui");
        const auto docPath = tempDir / "ui" / "dirty_hud.kiteasset";

        {
            auto scene = std::make_shared<Kite::Scene>();
            auto entity = scene->CreateEntityWithUUID(Kite::UUID(3001), "CanvasHost");
            auto& uic = entity.AddComponent<Kite::UICanvasComponent>("assets/ui/dirty_hud.kiteasset");
            uic.Document = std::make_shared<Kite::UIDocument>();
            uic.Document->SetFilePath(docPath.string());
            uic.Document->SetDirty(true);

            Kite::EntityPropertySnapshot snap;
            Kite::ComponentWriteContext wctx{ scene->GetRegistry(), static_cast<entt::entity>(entity), nullptr, false };
            CODEC_TEST_CHECK(Kite::SceneComponentCodec::WriteEntitySnapshot(wctx, snap), "Snapshot with dirty UIDocument failed");

            Kite::SceneSerializer serializer(scene.get());
            const std::string yaml = serializer.SerializeToString();
            CODEC_TEST_CHECK(yaml.find("UICanvasComponent:") != std::string::npos, "SerializeToString omitted UICanvasComponent");
        }

        CODEC_TEST_CHECK(!std::filesystem::exists(docPath), "SerializeToString / WriteEntitySnapshot must NOT write Canvas documents to disk");
        std::filesystem::remove_all(tempDir);
        return true;
    }

    bool TestYamlRoundTripPluginsAndFailureGuards() {
        Kite::RegisterRuntimeComponentCodecs();

        // 1. Legacy RigidBody3D with embedded shape fields + Plugin ExtensionDocument + Passive section + Inline VFX
        auto src = std::make_shared<Kite::Scene>();
        auto e = src->CreateEntityWithUUID(Kite::UUID(4001), "LegacyAndInline");
        e.AddComponent<Kite::TagComponent>("LegacyCarrier");
        auto& policy = e.AddComponent<Kite::SimulationPolicyComponent>();
        policy.OptIn = true;
        policy.PinnedFullRate = true;
        policy.AllowThrottle = false;
        policy.AllowDormancy = true;
        policy.AllowPhysicsDetachment = true;
        policy.InterestPoint = true;
        policy.TierOverride = Kite::SimulationTierOverride::Far;
        policy.MaxDeferralTicks = 17;
        policy.Priority = -42;

        auto& eCol = e.AddComponent<Kite::CollisionShape3D>(Kite::CollisionShapeType::Box, glm::vec3(1.0f, 0.5f, 2.0f));
        eCol.Offset = { 0.5f, 1.25f, -0.25f };
        eCol.Rotation = glm::normalize(glm::angleAxis(glm::radians(60.0f), glm::vec3(0.0f, 0.0f, 1.0f)));

        auto& eCC = e.AddComponent<Kite::CompoundCollider3D>();
        eCC.AllowRuntimeShapeMutation = true;
        {
            Kite::CompoundSubShapeEntry s0;
            s0.ShapeType = Kite::CollisionShapeType::Box;
            s0.HalfExtent = { 0.5f, 0.25f, 0.5f };
            s0.SurfaceTag = "MetalArm";
            s0.SubShapeTag = "Left";
            eCC.SubShapes.push_back(s0);

            Kite::CompoundSubShapeEntry s1;
            s1.ShapeType = Kite::CollisionShapeType::Capsule;
            s1.Radius = 0.2f;
            s1.HalfHeight = 0.4f;
            s1.CapsuleAxis = 0;
            s1.IsTrigger = true;
            s1.SurfaceTag = "Zone";
            eCC.SubShapes.push_back(s1);
        }

        auto& vfx = e.AddComponent<Kite::VFXComponent>();
        vfx.BindingMode = Kite::VFXBindingMode::Inline;
        vfx.InlineDefinition.Name = "InlineSmoke";

        auto& m24Mesh = e.AddComponent<Kite::MeshInstance3D>();
        m24Mesh.AssetPath = "builtin://cube";
        m24Mesh.ReceiveDecals = false;
        m24Mesh.DecalReceiverMask = 0x03u;

        auto& m24Skel = e.AddComponent<Kite::SkeletalMeshComponent>();
        m24Skel.AssetPath = "assets/chars/hero.kiteasset";
        m24Skel.ReceiveDecals = false;
        m24Skel.DecalReceiverMask = 0x06u;

        auto& m24Probe = e.AddComponent<Kite::ReflectionProbeComponent>();
        m24Probe.StorageMode = Kite::ReflectionProbeStorageMode::Octahedral;

        auto& m24Decal = e.AddComponent<Kite::DecalVolumeComponent>();
        m24Decal.MaterialPath = "assets/materials/scorch.kiteasset";
        m24Decal.BoxExtents = { 1.5f, 2.5f, 3.5f };
        m24Decal.Priority = 11;
        m24Decal.SortOrder = -4;
        m24Decal.LayerMask = 0x0Fu;
        m24Decal.ChannelMask = Kite::DecalChannelMask::BaseColor | Kite::DecalChannelMask::Normal;
        m24Decal.NormalBlendMode = Kite::DecalNormalBlendMode::LinearBlend;
        m24Decal.Opacity = 0.65f;
        m24Decal.AffectSkeletalMeshes = false;

        src->StorePassiveSection(e, "VehicleCustomSection", { "      GearCount: 6" });

        Kite::SceneSerializer writer(src.get());
        std::string yaml = writer.SerializeToString();
        CODEC_TEST_CHECK(!yaml.empty(), "SerializeToString failed");

        // Verify Level 0 SceneDataDocument preserves M24 DecalVolumeComponent / StorageMode / receiver masks verbatim.
        Kite::SceneData level0Data;
        CODEC_TEST_CHECK(Kite::SceneDataDocument::Deserialize(yaml, level0Data), "Level 0 SceneDataDocument::Deserialize failed");
        const std::string level0Yaml = Kite::SceneDataDocument::Serialize(level0Data);
        CODEC_TEST_CHECK(level0Yaml.find("DecalVolumeComponent:") != std::string::npos &&
            level0Yaml.find("StorageMode: Octahedral") != std::string::npos &&
            level0Yaml.find("ChannelMask: BaseColor|Normal") != std::string::npos &&
            level0Yaml.find("DecalReceiverMask:") != std::string::npos,
            "Level 0 SceneDataDocument lost M24 passive sections");

        // Append an KitePlugin_ ExtensionDocument + a legacy RigidBody3D-with-inline-shape entity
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
            "    KitePlugin_746573742f657874:\n"
            "      Schema: 1\n"
            "      Required: false\n"
            "      EntityReferences: false\n"
            "      Payload: 68656c6c6f\n";
        yaml += pluginSection;

        auto dst = std::make_shared<Kite::Scene>();
        Kite::SceneSerializer reader(dst.get());
        CODEC_TEST_CHECK(reader.DeserializeFromString(yaml), "DeserializeFromString with inline VFX, legacy shape, and plugin section failed");

        auto dstE1 = dst->GetEntityByUUID(Kite::UUID(4001));
        CODEC_TEST_CHECK(dstE1 && dstE1.HasComponent<Kite::VFXComponent>(), "Inline VFX missing after YAML round-trip");
        CODEC_TEST_CHECK(dstE1.GetComponent<Kite::VFXComponent>().InlineDefinition.Name == "InlineSmoke", "Inline VFX name mismatch");
        CODEC_TEST_CHECK(dstE1.HasComponent<Kite::SimulationPolicyComponent>() &&
            dstE1.GetComponent<Kite::SimulationPolicyComponent>() == policy,
            "Canonical scene YAML round-trips all authored simulation policy fields");
        CODEC_TEST_CHECK(dstE1.HasComponent<Kite::MeshInstance3D>() &&
            !dstE1.GetComponent<Kite::MeshInstance3D>().ReceiveDecals &&
            dstE1.GetComponent<Kite::MeshInstance3D>().DecalReceiverMask == 0x03u,
            "MeshInstance3D decal receiver fields lost across YAML round-trip");
        CODEC_TEST_CHECK(dstE1.HasComponent<Kite::SkeletalMeshComponent>() &&
            !dstE1.GetComponent<Kite::SkeletalMeshComponent>().ReceiveDecals &&
            dstE1.GetComponent<Kite::SkeletalMeshComponent>().DecalReceiverMask == 0x06u,
            "SkeletalMeshComponent decal receiver fields lost across YAML round-trip");
        CODEC_TEST_CHECK(dstE1.HasComponent<Kite::ReflectionProbeComponent>() &&
            dstE1.GetComponent<Kite::ReflectionProbeComponent>().StorageMode == Kite::ReflectionProbeStorageMode::Octahedral,
            "ReflectionProbeComponent StorageMode lost across YAML round-trip");
        CODEC_TEST_CHECK(dstE1.HasComponent<Kite::DecalVolumeComponent>() &&
            dstE1.GetComponent<Kite::DecalVolumeComponent>().AuthoredEquals(m24Decal),
            "DecalVolumeComponent fields lost across YAML round-trip");
        CODEC_TEST_CHECK(dstE1.HasComponent<Kite::CollisionShape3D>() &&
            NearVec3(dstE1.GetComponent<Kite::CollisionShape3D>().Offset, eCol.Offset) &&
            std::abs(glm::dot(dstE1.GetComponent<Kite::CollisionShape3D>().Rotation, eCol.Rotation)) > 0.9999f,
            "Canonical scene YAML round-trips CollisionShape3D Rotation and Offset");
        CODEC_TEST_CHECK(dstE1.HasComponent<Kite::CompoundCollider3D>() &&
            dstE1.GetComponent<Kite::CompoundCollider3D>().AllowRuntimeShapeMutation &&
            dstE1.GetComponent<Kite::CompoundCollider3D>().SubShapes.size() == 2 &&
            dstE1.GetComponent<Kite::CompoundCollider3D>().SubShapes[1].CapsuleAxis == 0 &&
            dstE1.GetComponent<Kite::CompoundCollider3D>().SubShapes[1].IsTrigger &&
            dstE1.GetComponent<Kite::CompoundCollider3D>().SubShapes[0].SurfaceTag == "MetalArm",
            "Canonical scene YAML round-trips CompoundCollider3D");
        CODEC_TEST_CHECK(dst->HasPassiveSections(dstE1), "Passive section lost");

        auto dstE2 = dst->GetEntityByUUID(Kite::UUID(4002));
        CODEC_TEST_CHECK(dstE2 && dstE2.HasComponent<Kite::RigidBody3D>() && dstE2.HasComponent<Kite::CollisionShape3D>(),
            "Legacy RigidBody3D inline shape failed to populate CollisionShape3D");
        CODEC_TEST_CHECK(dstE2.GetComponent<Kite::CollisionShape3D>().ShapeType == Kite::CollisionShapeType::Sphere,
            "Legacy inline shape type mismatch");
        CODEC_TEST_CHECK(Near(dstE2.GetComponent<Kite::CollisionShape3D>().Radius, 2.5f),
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
        Kite::SceneSerializer badReader(dst.get());
        CODEC_TEST_CHECK(!badReader.DeserializeFromString(badVfxYaml), "Unclosed VFX InlineEffectBegin must fail deserialization");

        return true;
    }

} // namespace

int main() {
    Kite::Log::Init();
    Kite::JobSystem::Init(2);

    bool ok = true;
    ok &= TestAllComponentsSnapshotRoundTrip();
    ok &= TestDiffAndApplyPatch();
    ok &= TestZeroDiskIOOnSnapshotAndSerializeToString();
    ok &= TestYamlRoundTripPluginsAndFailureGuards();

    Kite::JobSystem::Shutdown();
    if (!ok) return 1;
    std::cout << "[PASS] SceneCodecUnitTests (100%)" << std::endl;
    return 0;
}
