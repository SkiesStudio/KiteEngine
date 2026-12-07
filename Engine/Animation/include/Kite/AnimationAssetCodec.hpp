#pragma once
#include <Kite/Export.hpp>

#include <Kite/AnimationDefinition.hpp>
#include <Kite/AnimationResources.hpp>
#include <Kite/PoseSearchDatabase.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/AssetDSL.hpp>
#include <string>
#include <vector>
#include <memory>
#include <span>
#include <unordered_map>

namespace Kite {

    class AnimationClip;
    class AnimationStateMachine;

    class AnimationAssetCodec {
    public:
        // --- Atomic File IO Utilities ---
        KITE_API static bool WriteTextFileAtomically(const std::string& filepath, const std::string& text, std::string* outError = nullptr);
        KITE_API static bool WriteBinaryFileAtomically(const std::string& filepath, const void* data, size_t size, std::string* outError = nullptr);

        // --- Skeleton Codec ---
        KITE_API static bool EncodeSkeleton(const SkeletonDefinition& def, AssetDocument& outDoc);
        KITE_API static bool DecodeSkeleton(const AssetDocument& doc, SkeletonDefinition& outDef, std::string* outError = nullptr);
        KITE_API static bool SaveSkeleton(const std::string& filepath, const SkeletonDefinition& def, std::string* outError = nullptr);
        KITE_API static bool LoadSkeleton(const std::string& filepath, SkeletonDefinition& outDef, std::string* outError = nullptr);

        // --- Skeletal Mesh Codec ---
        KITE_API static bool EncodeSkeletalMesh(const SkeletalMeshDefinition& def, AssetDocument& outDoc);
        KITE_API static bool DecodeSkeletalMesh(const AssetDocument& doc, SkeletalMeshDefinition& outDef, std::string* outError = nullptr);
        KITE_API static bool SaveSkeletalMesh(const std::string& filepath, const SkeletalMeshDefinition& def, std::string* outError = nullptr);
        KITE_API static bool LoadSkeletalMesh(const std::string& filepath, SkeletalMeshDefinition& outDef, std::string* outError = nullptr);

        // --- Animation Clip Codec ---
        KITE_API static bool EncodeAnimationClip(const AnimationClipDefinition& def, AssetDocument& outDoc);
        KITE_API static bool DecodeAnimationClip(const AssetDocument& doc, AnimationClipDefinition& outDef, std::string* outError = nullptr);
        KITE_API static bool SaveAnimationClip(const std::string& filepath, const AnimationClipDefinition& def, std::string* outError = nullptr);
        KITE_API static bool LoadAnimationClip(const std::string& filepath, AnimationClipDefinition& outDef, std::string* outError = nullptr);

        // --- Animator Controller Codec ---
        KITE_API static bool EncodeAnimatorController(const AnimatorControllerDefinition& def, AssetDocument& outDoc);
        KITE_API static bool DecodeAnimatorController(const AssetDocument& doc, AnimatorControllerDefinition& outDef, std::string* outError = nullptr);
        KITE_API static bool SaveAnimatorController(const std::string& filepath, const AnimatorControllerDefinition& def, std::string* outError = nullptr);
        KITE_API static bool LoadAnimatorController(const std::string& filepath, AnimatorControllerDefinition& outDef, std::string* outError = nullptr);

        // --- Retarget Profile Codec ---
        KITE_API static bool EncodeRetargetProfile(const AnimationRetargetProfileDefinition& def, AssetDocument& outDoc);
        KITE_API static bool DecodeRetargetProfile(const AssetDocument& doc, AnimationRetargetProfileDefinition& outDef, std::string* outError = nullptr);
        KITE_API static bool SaveRetargetProfile(const std::string& filepath, const AnimationRetargetProfileDefinition& def, std::string* outError = nullptr);
        KITE_API static bool LoadRetargetProfile(const std::string& filepath, AnimationRetargetProfileDefinition& outDef, std::string* outError = nullptr);

        // --- Pose Search Database Codec ---
        KITE_API static bool EncodePoseSearchDatabase(const PoseSearchDatabaseDefinition& def, AssetDocument& outDoc);
        KITE_API static bool DecodePoseSearchDatabase(const AssetDocument& doc, PoseSearchDatabaseDefinition& outDef, std::string* outError = nullptr);
        KITE_API static bool SavePoseSearchDatabase(const std::string& filepath, const PoseSearchDatabaseDefinition& def, std::string* outError = nullptr);
        KITE_API static bool LoadPoseSearchDatabase(const std::string& filepath, PoseSearchDatabaseDefinition& outDef, std::string* outError = nullptr);

        // --- State Machine Compilation & Extraction ---
        KITE_API static std::shared_ptr<AnimationStateMachine> CompileStateMachineFromDefinition(const AnimatorControllerDefinition& def,
            std::shared_ptr<const Skeleton> skeleton = nullptr, const std::string& ownerPath = "", std::string* diagnostic = nullptr,
            const std::unordered_map<std::string, std::shared_ptr<const AnimationClip>>* inMemoryClips = nullptr);
        KITE_API static AnimatorControllerDefinition ExtractDefinitionFromStateMachine(const AnimationStateMachine& sm,
            const Skeleton* skeleton = nullptr, std::string* diagnostic = nullptr);
        KITE_API static std::string EncodeControllerToText(const AnimatorControllerDefinition& def);
        KITE_API static bool DecodeControllerFromText(const std::string& text, AnimatorControllerDefinition& outDef, std::string* outError = nullptr);

        KITE_API static bool EncodeGeometry(const SkeletalMeshData& data, const std::string& signature,
                                   std::vector<uint8_t>& bytes, std::string* diagnostic = nullptr);
        KITE_API static bool EncodeGeometryWithLODs(const SkeletalMeshData& data,
                                           const std::string& signature,
                                           const SHA256Digest& productKey,
                                           const SkeletalMeshLODProfile& lodProfile,
                                           bool generateLODs,
                                           std::vector<uint8_t>& outBytes,
                                           std::string* diagnostic = nullptr,
                                           SkeletalMeshLODChain* outChain = nullptr,
                                           bool generateClusters = false,
                                           SkeletalClusterData* outClusters = nullptr);
        KITE_API static bool DecodeGeometry(std::span<const uint8_t> bytes, SkeletalMeshData& data,
                                   std::string* signature = nullptr, std::string* diagnostic = nullptr,
                                   const std::string& expectedSignature = "");

        // --- Binary Cooked Geometry Baking & Loading ---
        KITE_API static bool BakeSkeletalMeshGeometry(const std::string& binaryPath, const SkeletalMeshData& data, const std::string& skeletonSignature, std::string* outError = nullptr);
        KITE_API static bool BakeSkeletalMeshGeometryWithLODs(const std::string& binaryPath,
                                                     const SkeletalMeshData& data,
                                                     const std::string& skeletonSignature,
                                                     const SHA256Digest& productKey,
                                                     const SkeletalMeshLODProfile& lodProfile,
                                                     bool generateLODs = true,
                                                     std::string* outError = nullptr,
                                                     SkeletalMeshLODChain* outChain = nullptr,
                                                     bool generateClusters = false,
                                                     SkeletalClusterData* outClusters = nullptr);
        KITE_API static bool LoadSkeletalMeshGeometry(const std::string& binaryPath, SkeletalMeshData& outData, std::string* outSignature = nullptr, std::string* outError = nullptr);

        // --- Dependency Graph Enumeration (M21-A1.3) ---
        KITE_API static std::vector<AnimationDependencyEdge> EnumerateAnimationDependencies(const SkeletonDefinition& def);
        KITE_API static std::vector<AnimationDependencyEdge> EnumerateAnimationDependencies(const SkeletalMeshDefinition& def);
        KITE_API static std::vector<AnimationDependencyEdge> EnumerateAnimationDependencies(const AnimationClipDefinition& def);
        KITE_API static std::vector<AnimationDependencyEdge> EnumerateAnimationDependencies(const AnimatorControllerDefinition& def);
        KITE_API static std::vector<AnimationDependencyEdge> EnumerateAnimationDependencies(const AnimationRetargetProfileDefinition& def);
        KITE_API static std::vector<AnimationDependencyEdge> EnumerateAnimationDependencies(const PoseSearchDatabaseDefinition& def);
        KITE_API static bool EnumerateAnimationDependenciesFromFile(const std::filesystem::path& filepath,
                                                           std::vector<AnimationDependencyEdge>& outDeps,
                                                           std::string* outError = nullptr);
    };

}

