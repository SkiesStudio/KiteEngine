add_library(KiteSceneData STATIC
    src/SceneData.cpp
    src/SceneExtension.cpp
    src/ExtensionDocument.cpp
    src/ComponentCodec.cpp
    src/SceneComponentCodec.cpp
    src/Entity.cpp
    src/SceneCommandBuffer.cpp
    src/SceneDataDocument.cpp
)
add_library(Kite::SceneData ALIAS KiteSceneData)
target_include_directories(KiteSceneData PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/entt/src>
)
target_link_libraries(KiteSceneData PUBLIC Kite::Core)
