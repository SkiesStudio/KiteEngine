add_library(KiteSceneData OBJECT
    src/SceneData.cpp
    src/SceneExtension.cpp
    src/ExtensionDocument.cpp
    src/PropertyReflection.cpp
    src/ReflectedComponentCodec.cpp
    src/ComponentCodec.cpp
    src/SceneComponentCodec.cpp
    src/Entity.cpp
    src/SceneCommandBuffer.cpp
    src/SceneDataDocument.cpp
    src/WorldPartitionDocument.cpp
    src/WorldRecords.cpp
    src/WorldManifest.cpp
)
add_library(Kite::SceneData ALIAS KiteSceneData)
target_include_directories(KiteSceneData PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/entt/src>
)
target_link_libraries(KiteSceneData PUBLIC Kite::Core)

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KiteSceneData PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
