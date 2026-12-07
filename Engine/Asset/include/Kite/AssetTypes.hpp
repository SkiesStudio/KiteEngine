#pragma once
#include <Kite/Path.hpp>
#include <Kite/Types.hpp>
#include <Kite/AssetDSL.hpp>
#include <string>
#include <string_view>
#include <filesystem>
#include <algorithm>

namespace Kite {

    enum class AssetType : uint16_t {
        None = 0,
        Scene,
        Mesh,
        Prefab,
        Material,
        PhysicsMaterial,
        PhysicsRagdoll,
        Script,
        Texture,
        Audio,
        Font,
        ParticleEmitter,
        Canvas,
        Terrain,
        Skeleton,
        SkeletalMesh,
        AnimationClip,
        AnimatorController,
        AnimationRetargetProfile,
        NavMesh,
        FoliageSpecies,
        MaterialInstance,
        MaterialFunction,
        PoseSearchDatabase,
        VectorField
    };

    inline const char* AssetTypeToString(AssetType type) {
        switch (type) {
            case AssetType::Scene:           return "Scene";
            case AssetType::Mesh:            return "Mesh";
            case AssetType::Prefab:          return "Prefab";
            case AssetType::Material:        return "Material";
            case AssetType::PhysicsMaterial: return "PhysicsMaterial";
            case AssetType::PhysicsRagdoll:  return "PhysicsRagdoll";
            case AssetType::Script:          return "Script";
            case AssetType::Texture:         return "Texture";
            case AssetType::Audio:           return "Audio";
            case AssetType::Font:            return "Font";
            case AssetType::ParticleEmitter: return "ParticleEmitter";
            case AssetType::Canvas:          return "Canvas";
            case AssetType::Terrain:         return "Terrain";
            case AssetType::Skeleton:        return "Skeleton";
            case AssetType::SkeletalMesh:    return "SkeletalMesh";
            case AssetType::AnimationClip:   return "AnimationClip";
            case AssetType::AnimatorController: return "AnimatorController";
            case AssetType::AnimationRetargetProfile: return "AnimationRetargetProfile";
            case AssetType::NavMesh:         return "NavMesh";
            case AssetType::FoliageSpecies:  return "FoliageSpecies";
            case AssetType::MaterialInstance: return "MaterialInstance";
            case AssetType::MaterialFunction: return "MaterialFunction";
            case AssetType::PoseSearchDatabase: return "PoseSearchDatabase";
            case AssetType::VectorField:      return "VectorField";
            case AssetType::None:
            default:                         return "None";
        }
    }

    inline AssetType AssetTypeFromString(std::string_view typeStr) {
        if (typeStr == "Scene")                                  return AssetType::Scene;
        if (typeStr == "Mesh")                                   return AssetType::Mesh;
        if (typeStr == "Prefab")                                 return AssetType::Prefab;
        if (typeStr == "Material")                               return AssetType::Material;
        if (typeStr == "PhysicsMaterial")                        return AssetType::PhysicsMaterial;
        if (typeStr == "PhysicsRagdoll")                         return AssetType::PhysicsRagdoll;
        if (typeStr == "Script")                                 return AssetType::Script;
        if (typeStr == "Texture" || typeStr == "Texture2D")      return AssetType::Texture;
        if (typeStr == "Audio")                                  return AssetType::Audio;
        if (typeStr == "Font")                                   return AssetType::Font;
        if (typeStr == "ParticleEmitter" || typeStr == "VFX")    return AssetType::ParticleEmitter;
        if (typeStr == "Canvas" || typeStr == "UI")              return AssetType::Canvas;
        if (typeStr == "Terrain")                                return AssetType::Terrain;
        if (typeStr == "Skeleton")                               return AssetType::Skeleton;
        if (typeStr == "SkeletalMesh")                           return AssetType::SkeletalMesh;
        if (typeStr == "AnimationClip" || typeStr == "Animation") return AssetType::AnimationClip;
        if (typeStr == "AnimatorController" || typeStr == "Animator") return AssetType::AnimatorController;
        if (typeStr == "AnimationRetargetProfile" || typeStr == "RetargetProfile") return AssetType::AnimationRetargetProfile;
        if (typeStr == "NavMesh")                                return AssetType::NavMesh;
        if (typeStr == "FoliageSpecies")                         return AssetType::FoliageSpecies;
        if (typeStr == "MaterialInstance")                       return AssetType::MaterialInstance;
        if (typeStr == "MaterialFunction")                       return AssetType::MaterialFunction;
        if (typeStr == "PoseSearchDatabase")                     return AssetType::PoseSearchDatabase;
        if (typeStr == "VectorField")                            return AssetType::VectorField;
        return AssetType::None;
    }

    inline AssetType GetAssetTypeFromPath(const std::filesystem::path& path) {
        std::string ext = path.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });

        if (ext == ".kitescene" || ext == ".scene") return AssetType::Scene;
        if (ext == ".kitefoliage") return AssetType::FoliageSpecies;
        if (ext == ".kiteasset") {
            AssetKind kind = AssetDSL::PeekAssetKindFromFile(PathToUtf8(path));
            switch (kind) {
                case AssetKind::Material:        return AssetType::Material;
                case AssetKind::ParticleEmitter: return AssetType::ParticleEmitter;
                case AssetKind::Texture:         return AssetType::Texture;
                case AssetKind::Canvas:          return AssetType::Canvas;
                case AssetKind::Mesh:            return AssetType::Mesh;
                case AssetKind::Terrain:         return AssetType::Terrain;
                case AssetKind::PhysicsMaterial: return AssetType::PhysicsMaterial;
                case AssetKind::PhysicsRagdoll:  return AssetType::PhysicsRagdoll;
                case AssetKind::Skeleton:        return AssetType::Skeleton;
                case AssetKind::SkeletalMesh:    return AssetType::SkeletalMesh;
                case AssetKind::AnimationClip:   return AssetType::AnimationClip;
                case AssetKind::AnimatorController: return AssetType::AnimatorController;
                case AssetKind::AnimationRetargetProfile: return AssetType::AnimationRetargetProfile;
                case AssetKind::Prefab:          return AssetType::Prefab;
                case AssetKind::NavMesh:         return AssetType::NavMesh;
                case AssetKind::FoliageSpecies:  return AssetType::FoliageSpecies;
                case AssetKind::MaterialInstance: return AssetType::MaterialInstance;
                case AssetKind::MaterialFunction: return AssetType::MaterialFunction;
                case AssetKind::PoseSearchDatabase: return AssetType::PoseSearchDatabase;
                case AssetKind::VectorField:      return AssetType::VectorField;
                default:                         return AssetType::None;
            }
        }
        if (ext == ".kitemat" || ext == ".amat" || ext == ".mat") return AssetType::Material;
        if (ext == ".kitematinst") return AssetType::MaterialInstance;
        if (ext == ".kitematfunc") return AssetType::MaterialFunction;
        if (ext == ".physmat") return AssetType::PhysicsMaterial;
        if (ext == ".kite" || ext == ".kitemesh" || ext == ".obj" || ext == ".gltf" || ext == ".glb" || ext == ".fbx") return AssetType::Mesh;
        if (ext == ".kiteterrain") return AssetType::Terrain;
        if (ext == ".kitenav") return AssetType::NavMesh;
        if (ext == ".hpp" || ext == ".cpp" || ext == ".cs" || ext == ".lua") return AssetType::Script;
        if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" || ext == ".hdr" ||
            ext == ".ies" || ext == ".cube") return AssetType::Texture;
        if (ext == ".wav" || ext == ".mp3" || ext == ".ogg" || ext == ".flac") return AssetType::Audio;
        if (ext == ".ttf" || ext == ".otf") return AssetType::Font;

        return AssetType::None;
    }

}
