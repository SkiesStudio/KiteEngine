add_library(AxleVFX STATIC
    src/ParticlePool.cpp
    src/ParticleEmitter.cpp
    src/ParticleSystem.cpp
    src/CurlNoise.cpp
    src/ParticleCollision.cpp
    src/ParticleForceField.cpp
    src/ParticleEffectDefinition.cpp
    src/ParticleEffectSerializer.cpp
    src/VFXAssetCodec.cpp
    src/VFXBlackboard.cpp
    src/VFXParameterDistribution.cpp
    src/VFXResourceCache.cpp
    src/VFXTransportController.cpp
    src/VFXEditorDocument.cpp
    src/ParticleMeshSampler.cpp
    src/VFXRibbonBuilder.cpp
    src/VFXScalability.cpp
    src/VFXInstancePool.cpp
    src/VFXRoutePolicy.cpp
    src/VFXGraph.cpp
    src/VFXProgramIR.cpp
    src/VFXHlslGenerator.cpp
)
add_library(Axle::VFX ALIAS AxleVFX)

target_include_directories(AxleVFX PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/glm>
)

target_link_libraries(AxleVFX
    PUBLIC
        Axle::Core
        Axle::Asset
)

axle_target_pch(AxleVFX CORE)
