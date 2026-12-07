add_library(KiteAnimation OBJECT
    src/Skeleton.cpp
    src/AnimationClip.cpp
    src/AnimationPose.cpp
    src/AnimationPoseSIMD.cpp
    src/AnimationPoseSIMD_AVX2.cpp
    src/QuantizedAnimationClip.cpp
    src/BlendSpace1D.cpp
    src/BlendSpace2D.cpp
    src/ControllerCompiler.cpp
    src/ActionLayerRuntime.cpp
    src/PoseInertializer.cpp
    src/PoseVMExecutor.cpp
    src/PoseVMExecutor_M38Ops.cpp
    src/AnimationStateMachine.cpp
    src/Animator.cpp
    src/AnimationIK.cpp
    src/AnimationIK_Procedural.cpp
    src/LocomotionWarping.cpp
    src/SpringBoneSolver.cpp
    src/SkeletalMesh.cpp
    src/SkeletalMeshLODBuilder.cpp
    src/SkeletalMeshImporter.cpp
    src/GltfSkeletalImporter.cpp
    src/FbxSkeletalImporter.cpp
    src/FbxCurveBaker.cpp
    src/AnimationDefinition.cpp
    src/AnimationAssetCodec.cpp
    src/AnimationControllerCompiler.cpp
    src/AnimationResources.cpp
    src/SkeletalClusterBuilder.cpp
    src/SkeletalMorphTargets.cpp
    src/SkeletalGeometryCodec.cpp
    src/AnimationRetargeter.cpp
    src/RuntimeRetargetTable.cpp
    src/PoseSearchDatabase.cpp
    src/PoseSearchAssetCodec.cpp
    src/RetargetEditorDocument.cpp
    src/AnimationEditorDocument.cpp
    src/AnimatorEditorDocument.cpp
)
add_library(Kite::Animation ALIAS KiteAnimation)

target_include_directories(KiteAnimation PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/glm>
)

target_include_directories(KiteAnimation PRIVATE
    ${CMAKE_SOURCE_DIR}/ThirdParty/cgltf
    ${CMAKE_SOURCE_DIR}/ThirdParty/ufbx
)

target_link_libraries(KiteAnimation
    PUBLIC
        Kite::Core
        Kite::Asset
    PRIVATE
        KiteMeshOptimizer
)

kite_target_pch(KiteAnimation CORE)

if(MSVC)
    set_source_files_properties(src/AnimationPoseSIMD_AVX2.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|i.86")
    set_source_files_properties(src/AnimationPoseSIMD_AVX2.cpp PROPERTIES COMPILE_OPTIONS "-mavx2;-mfma")
endif()

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KiteAnimation PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
