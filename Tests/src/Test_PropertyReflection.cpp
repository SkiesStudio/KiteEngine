#include <Kite/AnimationComponents.hpp>
#include <Kite/AudioComponents.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JointComponents.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/NavigationComponents.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PrefabComposer.hpp>
#include <Kite/PropertyReflection.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SceneTransactionHistory.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/UIComponents.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

    bool Check(bool condition, const char* message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    bool ApproxEq(float a, float b, float eps = 1e-4f) {
        return std::abs(a - b) <= eps;
    }

    std::filesystem::path GetSourceRoot() {
#ifdef KITE_SOURCE_DIR
        return std::filesystem::path(KITE_SOURCE_DIR);
#else
        return std::filesystem::current_path();
#endif
    }

    const Kite::IComponentCodec* FindCodecPtr(const Kite::ComponentCodecRegistry& codecs, std::string_view name) {
        auto reg = codecs.FindCodec(name);
        return reg ? reg->Codec.get() : nullptr;
    }

    std::string WriteYamlWithCodec(const Kite::IComponentCodec& codec, Kite::Scene& scene, Kite::Entity entity) {
        Kite::ComponentPropertyTree tree;
        Kite::ComponentWriteContext wctx{ scene.GetRegistry(), static_cast<entt::entity>(entity), nullptr, false };
        if (!codec.WritePropertyTree(wctx, tree)) {
            return {};
        }
        std::ostringstream oss;
        if (!codec.WriteYamlSection(wctx, tree, oss)) {
            return {};
        }
        return oss.str();
    }

    bool ReadYamlWithCodec(const Kite::IComponentCodec& codec, Kite::Scene& scene, Kite::Entity entity, const std::string& yaml) {
        std::vector<std::string> lines;
        std::istringstream iss(yaml);
        std::string line;
        bool first = true;
        while (std::getline(iss, line)) {
            if (first && line.find(':') != std::string::npos && line.find("      ") != 0) {
                first = false;
                continue;
            }
            first = false;
            lines.push_back(line);
        }
        Kite::ComponentPropertyTree tree;
        if (!codec.ReadYamlLines(lines, tree)) {
            return false;
        }
        Kite::ComponentReadContext rctx{ scene.GetRegistry(), static_cast<entt::entity>(entity), nullptr, false, nullptr };
        return codec.ReadPropertyTree(rctx, tree);
    }

    std::map<uint64_t, std::string> SplitEntityBlocksByUUID(const std::string& yaml) {
        std::map<uint64_t, std::string> blocks;
        std::istringstream iss(yaml);
        std::string line;
        uint64_t currentId = 0;
        std::ostringstream currentBlock;
        bool inEntity = false;
        constexpr std::string_view kPrefix = "  - Entity: ";
        while (std::getline(iss, line)) {
            if (line.rfind(kPrefix, 0) == 0) {
                if (inEntity) {
                    blocks[currentId] = currentBlock.str();
                    currentBlock.str("");
                    currentBlock.clear();
                }
                currentId = 0;
                try {
                    currentId = std::stoull(line.substr(kPrefix.size()));
                } catch (...) {}
                inEntity = true;
            }
            if (inEntity) {
                currentBlock << line << "\n";
            }
        }
        if (inEntity) {
            blocks[currentId] = currentBlock.str();
        }
        return blocks;
    }

} // namespace

int main() {
    bool ok = true;

    // 1. Cross-DLL EngineSubsystems & ReflectionRegistry checks
    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    ok &= Check(subsystems.InitAll(&dagErr), "EngineSubsystemRegistry::InitAll succeeds");

    (void)Kite::ComponentCodecRegistry::Get();
    (void)Kite::PrefabComposer::IsEntityRefProperty("TransformComponent", "");

    ok &= Check(subsystems.IsRegistered("ReflectionRegistry"),
                "EngineSubsystemRegistry must contain ReflectionRegistry");
    ok &= Check(subsystems.IsRegistered("ComponentCodecRegistry"),
                "EngineSubsystemRegistry must contain ComponentCodecRegistry");
    {
        std::string orderErr;
        const auto startupOrder = subsystems.ResolveStartupOrder(&orderErr);
        const auto itRefl = std::find(startupOrder.begin(), startupOrder.end(), "ReflectionRegistry");
        const auto itCodec = std::find(startupOrder.begin(), startupOrder.end(), "ComponentCodecRegistry");
        ok &= Check(itRefl != startupOrder.end() && itCodec != startupOrder.end() && itRefl < itCodec,
                    "ReflectionRegistry must initialize before ComponentCodecRegistry");
    }

    const auto& refl = Kite::ReflectionRegistry::Get();
    const auto& codecs = Kite::ComponentCodecRegistry::Get();
    ok &= Check(refl.Size() >= 45, "ReflectionRegistry must contain >= 45 component descriptors");

    for (const auto* desc : refl.GetAllTypes()) {
        ok &= Check(desc != nullptr && !desc->TypeName.empty(), "TypeDescriptor must have valid TypeName");
        ok &= Check(FindCodecPtr(codecs, desc->TypeName) != nullptr,
                    ("ComponentCodecRegistry missing codec for " + desc->TypeName).c_str());
        if (desc->Tier != Kite::ReflectionTier::CustomCodec) {
            ok &= Check(desc->HasComponentFn != nullptr && desc->EmplaceDefaultFn != nullptr &&
                        desc->RemoveComponentFn != nullptr && desc->ResetToDefaultFn != nullptr,
                        ("Non-CustomCodec descriptor missing BindComponentOps for " + desc->TypeName).c_str());
        }
    }

    // 2. All PropertyType PropertyTree & YAML round-trips
    {
        Kite::Scene scene;
        auto e = scene.CreateEntity("TestEntity");

        // Vec3, Quat (TransformComponent)
        {
            auto& tr = e.GetComponent<Kite::TransformComponent>();
            tr.Translation = { 1.5f, -2.5f, 3.25f };
            tr.Rotation = glm::normalize(glm::quat(0.9f, 0.1f, 0.2f, 0.3f));
            tr.Scale = { 2.0f, 0.5f, 3.0f };
            const auto* codec = FindCodecPtr(codecs, "TransformComponent");
            ok &= Check(codec != nullptr, "TransformComponent codec exists");
            const std::string yaml = WriteYamlWithCodec(*codec, scene, e);
            auto e2 = scene.CreateEntity("TargetTransform");
            ok &= Check(ReadYamlWithCodec(*codec, scene, e2, yaml), "TransformComponent YAML read succeeds");
            const auto& tr2 = e2.GetComponent<Kite::TransformComponent>();
            ok &= Check(ApproxEq(tr2.Translation.x, 1.5f) && ApproxEq(tr2.Translation.y, -2.5f) &&
                        ApproxEq(tr2.Scale.z, 3.0f),
                        "TransformComponent Vec3 round-trip matches");
        }

        // Color4, Vec4, AssetUUID, Float, Int32, Bool, HexYaml UInt32 (MeshInstance3D)
        {
            auto& mesh = e.AddComponent<Kite::MeshInstance3D>();
            mesh.AssetPath = "assets/meshes/hero.gltf";
            mesh.PatternMode = 2;
            mesh.TileScale = 7.5f;
            mesh.Color1 = { 0.1f, 0.2f, 0.3f, 0.4f };
            mesh.Color2 = { 0.5f, 0.6f, 0.7f, 0.8f };
            mesh.ReceiveDecals = false;
            mesh.DecalReceiverMask = 0x00FF00A5u;

            const auto* codec = FindCodecPtr(codecs, "MeshInstance3D");
            ok &= Check(codec != nullptr, "MeshInstance3D codec exists");
            const std::string yaml = WriteYamlWithCodec(*codec, scene, e);
            ok &= Check(yaml.find("DecalReceiverMask: 16711845") != std::string::npos,
                        "MeshInstance3D DecalReceiverMask serializes bitmask value");

            auto e2 = scene.CreateEntity("TargetMesh");
            ok &= Check(ReadYamlWithCodec(*codec, scene, e2, yaml), "MeshInstance3D YAML read succeeds");
            const auto& m2 = e2.GetComponent<Kite::MeshInstance3D>();
            ok &= Check(m2.AssetPath == "assets/meshes/hero.gltf" && m2.PatternMode == 2 &&
                        ApproxEq(m2.TileScale, 7.5f) && ApproxEq(m2.Color1.a, 0.4f) &&
                        !m2.ReceiveDecals && m2.DecalReceiverMask == 0x00FF00A5u,
                        "MeshInstance3D round-trip matches");
        }

        // Vec2, HexYaml CullingMask, SubStruct (CameraComponent)
        {
            auto& cam = e.AddComponent<Kite::CameraComponent>();
            cam.FOV = 62.5f;
            cam.CullingMask = 0x1234ABCDu;
            cam.ViewportRect = { 0.1f, 0.2f, 0.8f, 0.6f };
            cam.OverridePostProcess = true;
            cam.PostProcess.OverrideExposure = true;
            cam.PostProcess.Exposure = 2.25f;
            cam.PostProcess.OverrideBloomTint = true;
            cam.PostProcess.BloomTint = { 0.9f, 0.4f, 0.2f };

            const auto* codec = FindCodecPtr(codecs, "CameraComponent");
            ok &= Check(codec != nullptr, "CameraComponent codec exists");
            const std::string yaml = WriteYamlWithCodec(*codec, scene, e);
            ok &= Check(yaml.find("CullingMask: 305441741") != std::string::npos,
                        "CameraComponent CullingMask serializes bitmask value");

            auto e2 = scene.CreateEntity("TargetCam");
            ok &= Check(ReadYamlWithCodec(*codec, scene, e2, yaml), "CameraComponent YAML read succeeds");
            const auto& c2 = e2.GetComponent<Kite::CameraComponent>();
            ok &= Check(ApproxEq(c2.FOV, 62.5f) && c2.CullingMask == 0x1234ABCDu &&
                        ApproxEq(c2.ViewportRect.z, 0.8f) && c2.OverridePostProcess &&
                        c2.PostProcess.OverrideExposure && ApproxEq(c2.PostProcess.Exposure, 2.25f) &&
                        c2.PostProcess.OverrideBloomTint && ApproxEq(c2.PostProcess.BloomTint.g, 0.4f),
                        "CameraComponent SubStruct and CullingMask round-trip matches");
        }

        // IVec3, Enum, EntityUUID, Bitmask (SixDOFJoint3D, RigidBody3D)
        {
            auto& six = e.AddComponent<Kite::SixDOFJoint3D>();
            six.ConnectedEntityUUID = Kite::UUID(99887766554433ULL);
            six.LinearMotion = { Kite::SixDOFAxisMotion::Locked, Kite::SixDOFAxisMotion::Limited, Kite::SixDOFAxisMotion::Free };
            six.AngularMotion = { Kite::SixDOFAxisMotion::Free, Kite::SixDOFAxisMotion::Limited, Kite::SixDOFAxisMotion::Locked };
            six.LinearLimitMax = { 2.0f, 3.0f, 4.0f };

            const auto* sixCodec = FindCodecPtr(codecs, "SixDOFJoint3D");
            ok &= Check(sixCodec != nullptr, "SixDOFJoint3D codec exists");
            const std::string yaml = WriteYamlWithCodec(*sixCodec, scene, e);
            auto e2 = scene.CreateEntity("TargetSixDOF");
            ok &= Check(ReadYamlWithCodec(*sixCodec, scene, e2, yaml), "SixDOFJoint3D YAML read succeeds");
            const auto& six2 = e2.GetComponent<Kite::SixDOFJoint3D>();
            ok &= Check(static_cast<uint64_t>(six2.ConnectedEntityUUID) == 99887766554433ULL &&
                        six2.LinearMotion[0] == Kite::SixDOFAxisMotion::Locked &&
                        six2.LinearMotion[1] == Kite::SixDOFAxisMotion::Limited &&
                        six2.LinearMotion[2] == Kite::SixDOFAxisMotion::Free &&
                        six2.AngularMotion[0] == Kite::SixDOFAxisMotion::Free &&
                        ApproxEq(six2.LinearLimitMax.y, 3.0f),
                        "SixDOFJoint3D IVec3 & EntityUUID round-trip matches");

            auto& rb = e.AddComponent<Kite::RigidBody3D>();
            rb.MotionType = Kite::BodyMotionType::Kinematic;
            rb.IsDynamic = false;
            rb.CollisionDetection = Kite::CollisionDetectionMode::LinearCast;
            rb.AllowedDOFs = 0x15;
            const auto* rbCodec = FindCodecPtr(codecs, "RigidBody3D");
            ok &= Check(rbCodec != nullptr, "RigidBody3D codec exists");
            const std::string rbYaml = WriteYamlWithCodec(*rbCodec, scene, e);
            ok &= Check(ReadYamlWithCodec(*rbCodec, scene, e2, rbYaml), "RigidBody3D YAML read succeeds");
            const auto& rb2 = e2.GetComponent<Kite::RigidBody3D>();
            ok &= Check(rb2.MotionType == Kite::BodyMotionType::Kinematic && !rb2.IsDynamic &&
                        rb2.CollisionDetection == Kite::CollisionDetectionMode::LinearCast &&
                        rb2.AllowedDOFs == 0x15,
                        "RigidBody3D Enum & Bitmask round-trip matches");
        }
    }

    // 3. Edge Cases: SimulationPolicy StrictYaml, LayerComponent Clamp, GameplayTag Dedup, SubStruct YamlKeys, Aliases
    {
        Kite::Scene scene;
        auto e = scene.CreateEntity("EdgeEntity");

        // SimulationPolicyComponent StrictYaml rejection
        {
            const auto* simCodec = FindCodecPtr(codecs, "SimulationPolicyComponent");
            ok &= Check(simCodec != nullptr, "SimulationPolicyComponent codec exists");
            Kite::ComponentPropertyTree badTree;
            const std::vector<std::string> badLines = {
                "      OptIn: true",
                "      TierOverride: InvalidTierNameNotInEnum"
            };
            ok &= Check(!simCodec->ReadYamlLines(badLines, badTree),
                        "SimulationPolicyComponent StrictYaml rejects unknown TierOverride enum string");

            Kite::ComponentPropertyTree goodTree;
            const std::vector<std::string> goodLines = {
                "      OptIn: true",
                "      TierOverride: Far",
                "      Priority: -7"
            };
            ok &= Check(simCodec->ReadYamlLines(goodLines, goodTree),
                        "SimulationPolicyComponent valid YAML lines accepted");
            Kite::ComponentReadContext rctx{ scene.GetRegistry(), static_cast<entt::entity>(e), nullptr, false, nullptr };
            ok &= Check(simCodec->ReadPropertyTree(rctx, goodTree), "SimulationPolicyComponent ReadPropertyTree succeeds");
            const auto& sp = e.GetComponent<Kite::SimulationPolicyComponent>();
            ok &= Check(sp.OptIn && sp.TierOverride == Kite::SimulationTierOverride::Far && sp.Priority == -7,
                        "SimulationPolicyComponent parsed values match");
        }

        // LayerComponent clamp (>= 32)
        {
            const auto* layerCodec = FindCodecPtr(codecs, "LayerComponent");
            ok &= Check(layerCodec != nullptr, "LayerComponent codec exists");
            Kite::ComponentPropertyTree tree;
            tree.ComponentName = "LayerComponent";
            tree.Properties["Layer"] = Kite::PropertyValue::FromUInt64(99);
            Kite::ComponentReadContext rctx{ scene.GetRegistry(), static_cast<entt::entity>(e), nullptr, false, nullptr };
            ok &= Check(layerCodec->ReadPropertyTree(rctx, tree), "LayerComponent ReadPropertyTree succeeds");
            ok &= Check(e.GetComponent<Kite::LayerComponent>().Layer == Kite::LayerComponent::MaxLayerIndex,
                        "LayerComponent clamps Layer >= 32 to MaxLayerIndex (31)");
        }

        // GameplayTagComponent dedup & empty YAML round-trip
        {
            const auto* gtCodec = FindCodecPtr(codecs, "GameplayTagComponent");
            ok &= Check(gtCodec != nullptr, "GameplayTagComponent codec exists");
            Kite::ComponentPropertyTree tree;
            tree.ComponentName = "GameplayTagComponent";
            tree.Properties["Tags"] = Kite::PropertyValue::FromStringList({ "Player", "Hero", "Player", "", "Hero.Melee" });
            Kite::ComponentReadContext rctx{ scene.GetRegistry(), static_cast<entt::entity>(e), nullptr, false, nullptr };
            ok &= Check(gtCodec->ReadPropertyTree(rctx, tree), "GameplayTagComponent ReadPropertyTree succeeds");
            const auto& gt = e.GetComponent<Kite::GameplayTagComponent>();
            ok &= Check(gt.Tags.size() == 3 && gt.Tags[0] == "Player" && gt.Tags[1] == "Hero" && gt.Tags[2] == "Hero.Melee",
                        "GameplayTagComponent deduplicates and filters empty tags");

            auto eEmpty = scene.CreateEntity("EmptyTags");
            eEmpty.AddComponent<Kite::GameplayTagComponent>();
            const std::string emptyYaml = WriteYamlWithCodec(*gtCodec, scene, eEmpty);
            auto eEmptyTarget = scene.CreateEntity("EmptyTagsTarget");
            ok &= Check(ReadYamlWithCodec(*gtCodec, scene, eEmptyTarget, emptyYaml),
                        "GameplayTagComponent empty YAML round-trip succeeds");
            ok &= Check(eEmptyTarget.GetComponent<Kite::GameplayTagComponent>().Tags.empty(),
                        "GameplayTagComponent empty YAML preserves empty list");
        }

        // SubStruct YAML keys: SpotLightComponent (Shadows.* <-> Shadow*) and CharacterControllerComponent (Settings.* <-> bare key)
        {
            auto& spot = e.AddComponent<Kite::SpotLightComponent>();
            spot.Shadows.CastShadows = true;
            spot.Shadows.Bias = 0.0042f;
            spot.Shadows.NearPlane = 0.15f;
            const auto* spotCodec = FindCodecPtr(codecs, "SpotLightComponent");
            ok &= Check(spotCodec != nullptr, "SpotLightComponent codec exists");
            const std::string spotYaml = WriteYamlWithCodec(*spotCodec, scene, e);
            ok &= Check(spotYaml.find("ShadowBias:") != std::string::npos &&
                        spotYaml.find("CastShadows:") != std::string::npos,
                        "SpotLightComponent serializes Shadows.* using Shadow* YAML keys");

            auto& ccc = e.AddComponent<Kite::CharacterControllerComponent>();
            ccc.Settings.Radius = 0.65f;
            ccc.Settings.MaxAirJumps = 2;
            const auto* cccCodec = FindCodecPtr(codecs, "CharacterControllerComponent");
            ok &= Check(cccCodec != nullptr, "CharacterControllerComponent codec exists");
            const std::string cccYaml = WriteYamlWithCodec(*cccCodec, scene, e);
            ok &= Check(cccYaml.find("Radius:") != std::string::npos &&
                        cccYaml.find("Settings.Radius:") == std::string::npos,
                        "CharacterControllerComponent serializes Settings.* using bare YAML keys");
            auto eCcc = scene.CreateEntity("TargetCCC");
            ok &= Check(ReadYamlWithCodec(*cccCodec, scene, eCcc, cccYaml), "CharacterControllerComponent YAML read succeeds");
            ok &= Check(ApproxEq(eCcc.GetComponent<Kite::CharacterControllerComponent>().Settings.Radius, 0.65f) &&
                        eCcc.GetComponent<Kite::CharacterControllerComponent>().Settings.MaxAirJumps == 2,
                        "CharacterControllerComponent SubStruct values match");
        }

        // Legacy aliases (MeshComponent, RigidBodyComponent, CollisionShape) + inline CollisionShape inside RigidBodyComponent
        {
            const std::string legacySceneYaml = R"(# Kite Scene Definition File
Scene: LegacyAliasTest
Entities:
  - Entity: 1001
    TagComponent:
      Tag: LegacyBox
    TransformComponent:
      Translation: [ 0.0 , 1.0 , 0.0 ]
      Rotation: [ 1.0 , 0.0 , 0.0 , 0.0 ]
      Scale: [ 1.0 , 1.0 , 1.0 ]
    MeshComponent:
      PatternMode: 3
      TileScale: 2.0
    RigidBodyComponent:
      IsDynamic: false
      Mass: 42.0
      ShapeType: Sphere
      Radius: 1.75
)";
            Kite::Scene legacyScene;
            Kite::SceneSerializer serializer(&legacyScene);
            ok &= Check(serializer.DeserializeFromString(legacySceneYaml),
                        "Legacy section aliases (MeshComponent, RigidBodyComponent + inline CollisionShape) deserialize");
            auto ent = legacyScene.GetEntityByUUID(Kite::UUID(1001));
            ok &= Check(ent && ent.HasComponent<Kite::MeshInstance3D>() &&
                        ent.GetComponent<Kite::MeshInstance3D>().PatternMode == 3,
                        "MeshComponent alias populated MeshInstance3D");
            ok &= Check(ent.HasComponent<Kite::RigidBody3D>() &&
                        !ent.GetComponent<Kite::RigidBody3D>().IsDynamic &&
                        ApproxEq(ent.GetComponent<Kite::RigidBody3D>().Mass, 42.0f),
                        "RigidBodyComponent alias populated RigidBody3D");
            ok &= Check(ent.HasComponent<Kite::CollisionShape3D>() &&
                        ent.GetComponent<Kite::CollisionShape3D>().ShapeType == Kite::CollisionShapeType::Sphere &&
                        ApproxEq(ent.GetComponent<Kite::CollisionShape3D>().Radius, 1.75f),
                        "Legacy inline CollisionShape fields inside RigidBodyComponent populated CollisionShape3D");
        }
    }

    // 4. EntityRef Parity & UUID Remapping across CopyComponent + ReadPropertyTree
    {
        struct EntityRefCase {
            const char* Component;
            const char* Path;
            bool Expected;
        };
        const EntityRefCase cases[] = {
            { "PlayerControllerComponent", "PossessedPawnUUID", true },
            { "CameraFollowComponent", "FollowTarget", true },
            { "CameraFollowComponent", "LookAtTarget", true },
            { "BoneSocketComponent", "TargetEntityUUID", true },
            { "UICanvasComponent", "DataSourceEntityID", true },
            { "FixedJoint3D", "ConnectedEntityUUID", true },
            { "HingeJoint3D", "ConnectedEntityUUID", true },
            { "SliderJoint3D", "ConnectedEntityUUID", true },
            { "DistanceJoint3D", "ConnectedEntityUUID", true },
            { "ConeTwistJoint3D", "ConnectedEntityUUID", true },
            { "SixDOFJoint3D", "ConnectedEntityUUID", true },
            { "ScriptStackComponent", "Slots[0].EntityFields.Target", true },
            { "ScriptStackComponent", "Slots[0].Fields.Speed", false },
            { "MeshInstance3D", "MeshAsset", false },
            { "TagComponent", "Tag", false },
        };
        for (const auto& c : cases) {
            const bool viaPrefab = Kite::PrefabComposer::IsEntityRefProperty(c.Component, c.Path);
            const bool viaRefl = refl.IsEntityRefProperty(c.Component, c.Path);
            ok &= Check(viaPrefab == c.Expected && viaRefl == c.Expected,
                        (std::string("EntityRef parity check failed for ") + c.Component + "." + c.Path).c_str());
        }

        // CopyComponent & ReadPropertyTree UUIDMap remap + zero preservation
        Kite::Scene srcScene, dstScene;
        auto srcTarget = srcScene.CreateEntity("SrcTarget");
        auto srcHolder = srcScene.CreateEntity("SrcHolder");
        const Kite::UUID oldTargetId = srcTarget.GetUUID();
        srcHolder.AddComponent<Kite::CameraFollowComponent>().FollowTarget = oldTargetId;
        srcHolder.GetComponent<Kite::CameraFollowComponent>().LookAtTarget = Kite::UUID(0);
        srcHolder.AddComponent<Kite::HingeJoint3D>().ConnectedEntityUUID = oldTargetId;
        srcHolder.AddComponent<Kite::PlayerControllerComponent>().PossessedPawnUUID = oldTargetId;
        srcHolder.AddComponent<Kite::BoneSocketComponent>().TargetEntityUUID = oldTargetId;

        auto dstTarget = dstScene.CreateEntity("DstTarget");
        auto dstHolder = dstScene.CreateEntity("DstHolder");
        const Kite::UUID newTargetId = dstTarget.GetUUID();

        std::unordered_map<Kite::UUID, entt::entity> uuidMap;
        uuidMap[oldTargetId] = static_cast<entt::entity>(dstTarget);

        Kite::ComponentCopyContext copyCtx{
            dstScene.GetRegistry(), static_cast<entt::entity>(dstHolder),
            srcScene.GetRegistry(), static_cast<entt::entity>(srcHolder),
            uuidMap
        };
        for (const char* cname : { "CameraFollowComponent", "HingeJoint3D", "PlayerControllerComponent", "BoneSocketComponent" }) {
            const auto* codec = FindCodecPtr(codecs, cname);
            ok &= Check(codec != nullptr, "Remap codec exists");
            if (codec) codec->CopyComponent(copyCtx);
        }
        ok &= Check(dstHolder.GetComponent<Kite::CameraFollowComponent>().FollowTarget == newTargetId &&
                    static_cast<uint64_t>(dstHolder.GetComponent<Kite::CameraFollowComponent>().LookAtTarget) == 0 &&
                    dstHolder.GetComponent<Kite::HingeJoint3D>().ConnectedEntityUUID == newTargetId &&
                    dstHolder.GetComponent<Kite::PlayerControllerComponent>().PossessedPawnUUID == newTargetId &&
                    dstHolder.GetComponent<Kite::BoneSocketComponent>().TargetEntityUUID == newTargetId,
                    "CopyComponent remaps EntityRef UUIDs and preserves zero UUID");

        // Also test ReadPropertyTree remapping with ctx.EntityUUIDMap
        auto dstHolder2 = dstScene.CreateEntity("DstHolder2");
        Kite::ComponentPropertyTree hingeTree;
        Kite::ComponentWriteContext wctx{ srcScene.GetRegistry(), static_cast<entt::entity>(srcHolder), nullptr, false };
        const auto* hingeCodec = FindCodecPtr(codecs, "HingeJoint3D");
        ok &= Check(hingeCodec != nullptr && hingeCodec->WritePropertyTree(wctx, hingeTree),
                    "HingeJoint3D WritePropertyTree succeeds");
        Kite::ComponentReadContext rctx{ dstScene.GetRegistry(), static_cast<entt::entity>(dstHolder2), nullptr, false, &uuidMap };
        ok &= Check(hingeCodec != nullptr && hingeCodec->ReadPropertyTree(rctx, hingeTree),
                    "HingeJoint3D ReadPropertyTree with EntityUUIDMap succeeds");
        ok &= Check(dstHolder2.GetComponent<Kite::HingeJoint3D>().ConnectedEntityUUID == newTargetId,
                    "ReadPropertyTree remaps EntityRef via EntityUUIDMap");
    }

    // 5. Undo/Redo (SceneTransactionHistory) & ComponentPropertyTree Override Round-Trip
    {
        Kite::Scene scene;
        auto e = scene.CreateEntity("Actor");
        e.AddComponent<Kite::PointLightComponent>().Intensity = 3.0f;
        e.AddComponent<Kite::RigidBody3D>().Mass = 10.0f;

        Kite::SceneTransactionHistory history;
        ok &= Check(history.BeginEntityTransaction(scene, e, "Edit Actor Components"),
                    "BeginEntityTransaction succeeds");
        e.GetComponent<Kite::TransformComponent>().Translation = { 10.0f, 20.0f, 30.0f };
        e.GetComponent<Kite::PointLightComponent>().Intensity = 15.0f;
        e.GetComponent<Kite::PointLightComponent>().Shadows.Bias = 0.009f;
        e.GetComponent<Kite::RigidBody3D>().Mass = 25.0f;
        ok &= Check(history.CommitTransaction(scene), "CommitTransaction succeeds");

        ok &= Check(history.Undo(scene), "Undo succeeds");
        ok &= Check(ApproxEq(e.GetComponent<Kite::TransformComponent>().Translation.x, 0.0f) &&
                    ApproxEq(e.GetComponent<Kite::PointLightComponent>().Intensity, 3.0f) &&
                    ApproxEq(e.GetComponent<Kite::RigidBody3D>().Mass, 10.0f),
                    "Undo restores original TransformComponent, PointLightComponent, RigidBody3D");

        ok &= Check(history.Redo(scene), "Redo succeeds");
        ok &= Check(ApproxEq(e.GetComponent<Kite::TransformComponent>().Translation.x, 10.0f) &&
                    ApproxEq(e.GetComponent<Kite::PointLightComponent>().Intensity, 15.0f) &&
                    ApproxEq(e.GetComponent<Kite::PointLightComponent>().Shadows.Bias, 0.009f) &&
                    ApproxEq(e.GetComponent<Kite::RigidBody3D>().Mass, 25.0f),
                    "Redo reapplies committed reflected component edits");

        // PropertyTree diff/override application & revert
        Kite::ComponentPropertyTree baseTree;
        Kite::ComponentWriteContext wctx{ scene.GetRegistry(), static_cast<entt::entity>(e), nullptr, false };
        const auto* plCodec = FindCodecPtr(codecs, "PointLightComponent");
        ok &= Check(plCodec != nullptr && plCodec->WritePropertyTree(wctx, baseTree), "WritePropertyTree base PointLight succeeds");
        e.GetComponent<Kite::PointLightComponent>().Intensity = 99.0f;
        Kite::ComponentReadContext rctx{ scene.GetRegistry(), static_cast<entt::entity>(e), nullptr, false, nullptr };
        ok &= Check(plCodec != nullptr && plCodec->ReadPropertyTree(rctx, baseTree), "ReadPropertyTree revert PointLight succeeds");
        ok &= Check(ApproxEq(e.GetComponent<Kite::PointLightComponent>().Intensity, 15.0f),
                    "PointLightComponent override reverted via PropertyTree");
    }

    // 6. Golden Parity Round-Trip on Real Samples/ .kitescene Files
    {
        struct SampleSceneEntry {
            std::filesystem::path ProjectDir;
            std::filesystem::path ScenePath;
        };
        const std::filesystem::path root = GetSourceRoot();
        const std::vector<SampleSceneEntry> sampleScenes = {
            { root / "Samples" / "AnimationDemo", root / "Samples" / "AnimationDemo" / "assets" / "scenes" / "HumanoidLocomotion.kitescene" },
            { root / "Samples" / "Sandbox",       root / "Samples" / "Sandbox"       / "Content" / "scenes" / "M15_Showcase.kitescene" },
            { root / "Samples" / "Sandbox",       root / "Samples" / "Sandbox"       / "Content" / "scenes" / "Test.kitescene" },
            { root / "Samples" / "VFXDemo",       root / "Samples" / "VFXDemo"       / "assets" / "scenes" / "VFXGallery.kitescene" },
        };

        const auto originalAssetDir = Kite::FileSystem::GetAssetDirectory();
        const auto originalCwd = std::filesystem::current_path();
        for (const auto& entry : sampleScenes) {
            const auto& scenePath = entry.ScenePath;
            ok &= Check(std::filesystem::exists(scenePath),
                        ("Sample scene missing: " + scenePath.string()).c_str());
            if (!std::filesystem::exists(scenePath)) continue;

            std::error_code cwdEc;
            const auto contentDir = std::filesystem::exists(entry.ProjectDir / "Content")
                ? (entry.ProjectDir / "Content")
                : (entry.ProjectDir / "assets");
            Kite::FileSystem::SetAssetDirectory(contentDir);
            std::filesystem::current_path(entry.ProjectDir, cwdEc);

            Kite::Scene s1;
            Kite::SceneSerializer ser1(&s1);
            ok &= Check(ser1.Deserialize(scenePath),
                        ("Deserialize failed on " + scenePath.filename().string()).c_str());

            const size_t count1 = s1.GetRegistry().storage<Kite::IDComponent>().size();
            ok &= Check(count1 > 0, ("Sample scene had 0 entities: " + scenePath.filename().string()).c_str());

            const std::string yaml1 = ser1.SerializeToString();
            ok &= Check(!yaml1.empty(), ("SerializeToString empty on " + scenePath.filename().string()).c_str());

            Kite::Scene s2;
            Kite::SceneSerializer ser2(&s2);
            ok &= Check(ser2.DeserializeFromString(yaml1),
                        ("DeserializeFromString failed on " + scenePath.filename().string()).c_str());
            const size_t count2 = s2.GetRegistry().storage<Kite::IDComponent>().size();
            ok &= Check(count1 == count2,
                        ("Entity count mismatch after round-trip on " + scenePath.filename().string()).c_str());

            const std::string yaml2 = ser2.SerializeToString();
            ok &= Check(!yaml2.empty(), ("SerializeToString #2 empty on " + scenePath.filename().string()).c_str());

            Kite::Scene s3;
            Kite::SceneSerializer ser3(&s3);
            ok &= Check(ser3.DeserializeFromString(yaml2),
                        ("DeserializeFromString #2 failed on " + scenePath.filename().string()).c_str());
            const std::string yaml3 = ser3.SerializeToString();

            const auto blocks1 = SplitEntityBlocksByUUID(yaml1);
            const auto blocks2 = SplitEntityBlocksByUUID(yaml2);
            bool blocksMatch = (blocks1.size() == blocks2.size());
            if (blocksMatch) {
                for (const auto& [uuid, b1] : blocks1) {
                    const auto it2 = blocks2.find(uuid);
                    if (it2 == blocks2.end() || it2->second != b1) {
                        blocksMatch = false;
                        std::cerr << "[DIFF] " << scenePath.filename().string() << " entity " << uuid << "\n";
                        if (it2 != blocks2.end()) {
                            std::istringstream i1(b1), i2(it2->second);
                            std::string l1, l2;
                            int lineNo = 1;
                            while (static_cast<bool>(std::getline(i1, l1)) | static_cast<bool>(std::getline(i2, l2))) {
                                if (l1 != l2) {
                                    std::cerr << "  line " << lineNo << "\n    yaml1: " << l1 << "\n    yaml2: " << l2 << "\n";
                                    break;
                                }
                                l1.clear();
                                l2.clear();
                                ++lineNo;
                            }
                        }
                        break;
                    }
                }
            }
            ok &= Check(blocksMatch,
                        ("Entity block parity mismatch on " + scenePath.filename().string()).c_str());

            if (yaml1 != yaml3) {
                std::istringstream i1(yaml1), i3(yaml3);
                std::string l1, l3;
                int lineNo = 1;
                while (static_cast<bool>(std::getline(i1, l1)) | static_cast<bool>(std::getline(i3, l3))) {
                    if (l1 != l3) {
                        std::cerr << "[DIFF-2CYCLE] " << scenePath.filename().string() << " line " << lineNo
                                  << "\n  yaml1: " << l1 << "\n  yaml3: " << l3 << "\n";
                        break;
                    }
                    l1.clear();
                    l3.clear();
                    ++lineNo;
                }
            }
            ok &= Check(yaml1 == yaml3,
                        ("Non-idempotent 2-cycle YAML round-trip on " + scenePath.filename().string()).c_str());

            if (scenePath.filename() == "M15_Showcase.kitescene") {
                auto camEnt = s2.GetEntityByUUID(Kite::UUID(4361599153139633174ULL));
                ok &= Check(camEnt && camEnt.HasComponent<Kite::CameraComponent>() &&
                            ApproxEq(camEnt.GetComponent<Kite::CameraComponent>().FOV, 50.0f),
                            "M15_Showcase MainCamera CameraComponent FOV == 50.0");

                auto rectEnt = s2.GetEntityByUUID(Kite::UUID(6685389886940270039ULL));
                ok &= Check(rectEnt && rectEnt.HasComponent<Kite::RectLightComponent>() &&
                            ApproxEq(rectEnt.GetComponent<Kite::RectLightComponent>().Width, 4.0f),
                            "M15_Showcase StudioRectLight RectLightComponent Width == 4.0");

                auto spotEnt = s2.GetEntityByUUID(Kite::UUID(6722673130047384542ULL));
                ok &= Check(spotEnt && spotEnt.HasComponent<Kite::SpotLightComponent>() &&
                            spotEnt.GetComponent<Kite::SpotLightComponent>().Shadows.CastShadows &&
                            ApproxEq(spotEnt.GetComponent<Kite::SpotLightComponent>().Shadows.Bias, 0.002f),
                            "M15_Showcase SpotLight_1 SpotLightComponent Shadows preserved");
            }
            Kite::FileSystem::SetAssetDirectory(originalAssetDir);
            std::filesystem::current_path(originalCwd, cwdEc);
        }
    }

    // 7. M31 Navigation Components Reflection, YAML Round-Trip & BakedNavBytes Snapshot
    {
        ok &= Check(refl.FindType("NavMeshVolumeComponent") != nullptr &&
                    refl.FindType("NavMeshVolumeComponent")->Tier == Kite::ReflectionTier::HookedReflected,
                    "NavMeshVolumeComponent must be Tier-2 HookedReflected");
        for (const char* t1 : { "NavModifierVolumeComponent", "NavAgentComponent", "NavObstacleComponent", "NavLinkComponent" }) {
            const auto* d = refl.FindType(t1);
            ok &= Check(d != nullptr && d->Tier == Kite::ReflectionTier::PureReflected,
                        (std::string(t1) + " must be Tier-1 PureReflected").c_str());
        }

        auto srcScene = std::make_shared<Kite::Scene>();
        auto volEnt = srcScene->CreateEntity("NavVolume");
        auto& vol = volEnt.AddComponent<Kite::NavMeshVolumeComponent>();
        vol.HalfExtents = { 40.0f, 12.0f, 35.0f };
        vol.Priority = 7;
        vol.EnableDynamicObstacles = false;
        vol.GeometrySourceMask = Kite::NavGeoSource_Meshes | Kite::NavGeoSource_ExternalProviders;
        vol.BakedAssetPath = "assets/nav/TestScene.kitenav";
        vol.BakedAssetUUID = Kite::UUID(0xABCD12345678ULL);
        vol.MaxTileRebuildsPerTick = 6u;
        Kite::Navigation::NavAgentProfile bigAgent;
        bigAgent.AgentTypeId = 1u;
        bigAgent.Name = "Ogre";
        bigAgent.Radius = 1.1f;
        bigAgent.Height = 2.6f;
        vol.AgentProfiles.push_back(bigAgent);
        vol.AreaCosts[static_cast<size_t>(Kite::Navigation::NavAreaId::Road)] = 0.25f;
        vol.AreaCosts[static_cast<size_t>(Kite::Navigation::NavAreaId::Mud)] = 4.5f;
        vol.SurfaceAreaRules.push_back({ "Road", static_cast<uint32_t>(Kite::Navigation::NavAreaId::Road) });
        vol.SurfaceAreaRules.push_back({ "Swamp", static_cast<uint32_t>(Kite::Navigation::NavAreaId::Mud) });
        vol.RuntimeMounted = true;
        auto snapshotBytes = std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{ 1, 2, 3, 4 });
        vol.BakedNavBytes = snapshotBytes;

        auto modEnt = srcScene->CreateEntity("NavMod");
        auto& mod = modEnt.AddComponent<Kite::NavModifierVolumeComponent>();
        mod.Shape = static_cast<uint32_t>(Kite::Navigation::NavModifierShape::Cylinder);
        mod.Radius = 3.5f;
        mod.Height = 4.0f;
        mod.AreaId = static_cast<uint32_t>(Kite::Navigation::NavAreaId::Water);
        mod.Priority = 3;
        mod.AgentTypeMask = 0x3u;

        auto agEnt = srcScene->CreateEntity("NavAgent");
        auto& ag = agEnt.AddComponent<Kite::NavAgentComponent>();
        ag.AgentTypeId = 1u;
        ag.DriveMode = static_cast<uint32_t>(Kite::NavAgentDriveMode::RootMotion);
        ag.Speed = 6.5f;
        ag.YieldToPawnInput = false;
        ag.RepathDeviationThreshold = 1.25f;
        ag.CrowdHandle = 999ull;
        ag.HasDestination = true;

        auto obsEnt = srcScene->CreateEntity("NavObstacle");
        auto& obs = obsEnt.AddComponent<Kite::NavObstacleComponent>();
        obs.Shape = static_cast<uint32_t>(Kite::Navigation::NavObstacleShape::OrientedBox);
        obs.HalfExtents = { 2.0f, 1.5f, 0.75f };
        obs.CarveEnabled = false;
        obs.MoveThreshold = 0.35f;
        obs.RegisteredInWorld = true;

        auto lnkEnt = srcScene->CreateEntity("NavLink");
        auto& lnk = lnkEnt.AddComponent<Kite::NavLinkComponent>();
        lnk.StartOffset = { -2.0f, 0.0f, 0.0f };
        lnk.EndOffset = { 2.0f, 1.5f, 0.0f };
        lnk.Bidirectional = false;
        lnk.AreaId = static_cast<uint32_t>(Kite::Navigation::NavAreaId::Door);
        lnk.UserId = 77u;

        // Scene::Copy shares immutable BakedNavBytes O(1) while clearing runtime flags/handles
        auto copied = Kite::Scene::Copy(srcScene);
        auto cVol = copied->GetEntityByUUID(volEnt.GetUUID());
        auto cAg = copied->GetEntityByUUID(agEnt.GetUUID());
        auto cObs = copied->GetEntityByUUID(obsEnt.GetUUID());
        ok &= Check(cVol && cVol.HasComponent<Kite::NavMeshVolumeComponent>(), "Copied scene must have NavMeshVolumeComponent");
        const auto& cVolComp = cVol.GetComponent<Kite::NavMeshVolumeComponent>();
        ok &= Check(cVolComp.BakedNavBytes.get() == snapshotBytes.get() && !cVolComp.RuntimeMounted,
                    "Scene::Copy must share immutable BakedNavBytes pointer and clear RuntimeMounted");
        ok &= Check(cVolComp.AgentProfiles.size() == 2u && cVolComp.AgentProfiles[1].Name == "Ogre" &&
                    ApproxEq(cVolComp.AreaCosts[static_cast<size_t>(Kite::Navigation::NavAreaId::Mud)], 4.5f),
                    "Scene::Copy must preserve dynamic profiles and AreaCosts");
        ok &= Check(cAg.GetComponent<Kite::NavAgentComponent>().CrowdHandle == Kite::Navigation::kInvalidCrowdAgentHandle &&
                    !cAg.GetComponent<Kite::NavAgentComponent>().HasDestination,
                    "NavAgentComponent PostCopyFn must reset transient CrowdHandle/HasDestination");
        ok &= Check(!cObs.GetComponent<Kite::NavObstacleComponent>().RegisteredInWorld,
                    "NavObstacleComponent PostCopyFn must reset transient RegisteredInWorld");

        // Full SceneSerializer 2-cycle YAML round-trip (per-entity block parity + 2-cycle idempotency)
        const std::string navYaml0 = Kite::SceneSerializer(srcScene.get()).SerializeToString();
        Kite::Scene navRestored;
        ok &= Check(Kite::SceneSerializer(&navRestored).DeserializeFromString(navYaml0), "Nav scene YAML deserialize succeeds");
        const std::string navYaml1 = Kite::SceneSerializer(&navRestored).SerializeToString();
        Kite::Scene navRestored2;
        ok &= Check(Kite::SceneSerializer(&navRestored2).DeserializeFromString(navYaml1), "Nav scene YAML 2nd deserialize succeeds");
        const std::string navYaml2 = Kite::SceneSerializer(&navRestored2).SerializeToString();
        Kite::Scene navRestored3;
        ok &= Check(Kite::SceneSerializer(&navRestored3).DeserializeFromString(navYaml2), "Nav scene YAML 3rd deserialize succeeds");
        const std::string navYaml3 = Kite::SceneSerializer(&navRestored3).SerializeToString();

        const auto nb1 = SplitEntityBlocksByUUID(navYaml1);
        const auto nb2 = SplitEntityBlocksByUUID(navYaml2);
        ok &= Check(nb1 == nb2, "Nav components per-entity YAML blocks must match on round-trip");
        ok &= Check(navYaml1 == navYaml3, "Nav components 2-cycle YAML round-trip must be idempotent");

        auto rVol = navRestored.GetEntityByUUID(volEnt.GetUUID());
        auto rMod = navRestored.GetEntityByUUID(modEnt.GetUUID());
        auto rAg = navRestored.GetEntityByUUID(agEnt.GetUUID());
        auto rObs = navRestored.GetEntityByUUID(obsEnt.GetUUID());
        auto rLnk = navRestored.GetEntityByUUID(lnkEnt.GetUUID());
        ok &= Check(rVol && rVol.GetComponent<Kite::NavMeshVolumeComponent>().Priority == 7 &&
                    rVol.GetComponent<Kite::NavMeshVolumeComponent>().AgentProfiles.size() == 2u &&
                    rVol.GetComponent<Kite::NavMeshVolumeComponent>().SurfaceAreaRules.size() == 2u &&
                    ApproxEq(rVol.GetComponent<Kite::NavMeshVolumeComponent>().AreaCosts[static_cast<size_t>(Kite::Navigation::NavAreaId::Road)], 0.25f) &&
                    rMod && rMod.GetComponent<Kite::NavModifierVolumeComponent>().Shape == 1u &&
                    rAg && rAg.GetComponent<Kite::NavAgentComponent>().DriveMode == static_cast<uint32_t>(Kite::NavAgentDriveMode::RootMotion) &&
                    rObs && rObs.GetComponent<Kite::NavObstacleComponent>().Shape == 1u &&
                    rLnk && rLnk.GetComponent<Kite::NavLinkComponent>().UserId == 77u,
                    "All 5 Navigation components must round-trip faithfully via SceneSerializer");
    }

    // M29-D1.1a: SkeletalMeshComponent::EnableNaniteDeformation codec round-trip (default false -> true)
    {
        const auto* skelCodec = FindCodecPtr(codecs, "SkeletalMeshComponent");
        const auto* skelDesc = refl.FindType("SkeletalMeshComponent");
        ok &= Check(skelCodec != nullptr && skelDesc != nullptr,
                    "SkeletalMeshComponent codec and TypeDescriptor must be registered");
        if (skelCodec && skelDesc) {
            const auto* prop = skelDesc->FindProperty("EnableNaniteDeformation");
            ok &= Check(prop != nullptr && prop->Type == Kite::PropertyType::Bool,
                        "SkeletalMeshComponent TypeDescriptor must expose EnableNaniteDeformation bool property");

            Kite::Scene skelSrc;
            auto skelEnt = skelSrc.CreateEntity("OptInSkel");
            auto& smc = skelEnt.AddComponent<Kite::SkeletalMeshComponent>();
            ok &= Check(!smc.EnableNaniteDeformation,
                        "SkeletalMeshComponent::EnableNaniteDeformation must default to false");
            smc.AssetPath = "Characters/Hero.ksm";
            smc.EnableNaniteDeformation = true;

            const std::string skelYaml = WriteYamlWithCodec(*skelCodec, skelSrc, skelEnt);
            ok &= Check(skelYaml.find("EnableNaniteDeformation: true") != std::string::npos,
                        "SkeletalMeshComponent YAML writer must serialize EnableNaniteDeformation: true");

            Kite::Scene skelDst;
            auto dstEnt = skelDst.CreateEntity("RestoredSkel");
            ok &= Check(ReadYamlWithCodec(*skelCodec, skelDst, dstEnt, skelYaml),
                        "SkeletalMeshComponent YAML reader must succeed");
            ok &= Check(dstEnt.HasComponent<Kite::SkeletalMeshComponent>() &&
                        dstEnt.GetComponent<Kite::SkeletalMeshComponent>().EnableNaniteDeformation &&
                        dstEnt.GetComponent<Kite::SkeletalMeshComponent>().AssetPath == "Characters/Hero.ksm",
                        "SkeletalMeshComponent::EnableNaniteDeformation must round-trip via codec");
        }
    }

    subsystems.ShutdownAll();

    if (!ok) {
        std::cerr << "KiteReflectionAndSerializationTests FAILED\n";
        return 1;
    }
    std::cout << "KiteReflectionAndSerializationTests PASSED\n";
    return 0;
}
