add_library(KiteVFX OBJECT
    src/ParticlePool.cpp
    src/ParticleEmitter.cpp
    src/ParticleSystem.cpp
    src/CurlNoise.cpp
    src/ParticleCollision.cpp
    src/ParticleForceField.cpp
    src/ParticleVectorField.cpp
    src/ParticleEffectDefinition.cpp
    src/ParticleEffectSerializer.cpp
    src/ParticleEffectDeserializer.cpp
    src/VFXAssetCodec.cpp
    src/VFXBlackboard.cpp
    src/VFXParameterDistribution.cpp
    src/VFXResourceCache.cpp
    src/VFXTransportController.cpp
    src/VFXEditorDocument.cpp
    src/ParticleMeshSampler.cpp
    src/VFXBeamBuilder.cpp
    src/VFXRibbonBuilder.cpp
    src/VFXScalability.cpp
    src/VFXInstancePool.cpp
    src/VFXRoutePolicy.cpp
    src/VFXGraph.cpp
    src/VFXProgramIR.cpp
    src/VFXHlslGenerator.cpp
)
add_library(Kite::VFX ALIAS KiteVFX)

target_include_directories(KiteVFX PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/glm>
)

target_link_libraries(KiteVFX
    PUBLIC
        Kite::Core
        Kite::Asset
)

kite_target_pch(KiteVFX CORE)

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KiteVFX PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
