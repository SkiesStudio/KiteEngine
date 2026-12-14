add_library(KiteRHI OBJECT
    src/RHIDevice.cpp
    src/RHIDeviceSubmit.cpp
    src/RHIResource.cpp
    src/RHIResourceStateTracking.cpp
    src/RHIValidation.cpp
    src/RHISurface.cpp
    src/RHISwapChain.cpp
    src/RHIShader.cpp
    src/RHIShaderDxcCompile.cpp
    src/RHIShaderCacheIO.cpp
    src/RHIShaderReflection.cpp
    src/RHIShaderCache.cpp
    src/RHIShaderLibrary.cpp
    src/RHISlangCompiler.cpp
    src/RHIDriverPipelineCache.cpp
    src/RHIPipeline.cpp
    src/RHIBarrier.cpp
    src/RHICommandBuffer.cpp
    src/RHICommandBufferSubmit.cpp
    src/RHIIndirectCommandBatch.cpp
    src/RHIFrameContext.cpp
    src/RHIPresentationContext.cpp
    src/RHIBuffer.cpp
    src/RHIAccelerationStructure.cpp
    src/RHIStreamer.cpp
    src/RHITexture.cpp
    src/RHIViewTargets.cpp
    src/RHISwitcher.cpp
    src/RHIMesh.cpp
    src/RHIMeshProcedural.cpp
    src/RHISkinnedMesh.cpp
    src/RHISkinningPalettePool.cpp
    src/RHIMorphDeltaArena.cpp
    src/RHIMaterial.cpp
    src/RHIMaterial_Persistence.cpp
    src/RHISampler.cpp
    src/RHIDescriptorPool.cpp
    src/RHIDescriptorRing.cpp
    src/RHIBufferRing.cpp
    src/RHIBindless.cpp
    src/RHIBindless_Materials.cpp
    src/RHILight.cpp
    src/RHIParallelRecording.cpp
    src/RHITransientResources.cpp
    src/RHITransientAliasing.cpp
    src/RHIGPUBreadcrumbs.cpp
)
add_library(Kite::RHI ALIAS KiteRHI)

option(KITE_ENABLE_SLANG "Build the optional Slang graph compiler evaluation backend" OFF)
set(KITE_SLANG_SDK_ROOT "" CACHE PATH "Explicit installed Slang SDK root (optional evaluation only)")
set(KITE_SLANG_LIBRARY "")
set(KITE_SLANG_DXC_DIRECTORY "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64")
if(KITE_ENABLE_SLANG)
    if(NOT WIN32 OR NOT MSVC)
        message(FATAL_ERROR "The C12-05 Slang evaluation adapter currently requires Windows/MSVC")
    endif()
    if(NOT KITE_SLANG_SDK_ROOT)
        message(FATAL_ERROR "KITE_ENABLE_SLANG requires an explicit KITE_SLANG_SDK_ROOT")
    endif()
    get_filename_component(KITE_SLANG_RESOLVED_ROOT "${KITE_SLANG_SDK_ROOT}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    # A new SDK root must not retain old headers/imports from CMake's find cache.
    unset(KITE_SLANG_INCLUDE CACHE)
    unset(KITE_SLANG_IMPORT CACHE)
    find_path(KITE_SLANG_INCLUDE slang.h PATHS "${KITE_SLANG_RESOLVED_ROOT}/include/slang" "${KITE_SLANG_RESOLVED_ROOT}/include" NO_DEFAULT_PATH NO_CACHE REQUIRED)
    find_library(KITE_SLANG_IMPORT slang-compiler PATHS "${KITE_SLANG_RESOLVED_ROOT}/lib" NO_DEFAULT_PATH NO_CACHE REQUIRED)
    set(KITE_SLANG_LIBRARY "${KITE_SLANG_RESOLVED_ROOT}/bin/slang-compiler.dll")
    if(NOT EXISTS "${KITE_SLANG_LIBRARY}")
        message(FATAL_ERROR "Optional Slang SDK compiler DLL is missing: ${KITE_SLANG_LIBRARY}")
    endif()
    target_include_directories(KiteRHI PRIVATE "${KITE_SLANG_INCLUDE}")
    add_library(Slang::Compiler UNKNOWN IMPORTED)
    set_target_properties(Slang::Compiler PROPERTIES IMPORTED_LOCATION "${KITE_SLANG_IMPORT}")
    target_link_libraries(KiteRHI PRIVATE Slang::Compiler delayimp)
    # SDK C++ reflection methods are imported from the SDK library. Delay-loading
    # keeps the default DXC path runnable without loading Slang at process start.
    target_link_options(KiteRHI INTERFACE "/DELAYLOAD:slang-compiler.dll")
    # The adapter resolves the C entry point from the configured absolute DLL;
    # the import library is still required as an SDK integrity/configuration
    # probe, but is deliberately not linked into the product. This keeps the
    # default DXC process free of a Slang import table entry.
endif()
configure_file(src/SlangBuildConfig.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/SlangBuildConfig.hpp" @ONLY)
target_include_directories(KiteRHI PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")

target_include_directories(KiteRHI PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/NRI/Include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/dxc/inc>
)

target_link_libraries(KiteRHI
    PUBLIC
        Kite::Core
        Kite::Platform
        NRI
)

if(WIN32)
    # The pinned NRI build supplies the Vulkan declarations used for validation
    # prerequisite discovery; no SDK installation or vendor update is required.
    if(FETCHCONTENT_SOURCE_DIR_VULKAN_HEADERS)
        target_include_directories(KiteRHI PRIVATE "${FETCHCONTENT_SOURCE_DIR_VULKAN_HEADERS}/include")
    elseif(vulkan_headers_SOURCE_DIR)
        target_include_directories(KiteRHI PRIVATE "${vulkan_headers_SOURCE_DIR}/include")
    else()
        target_include_directories(KiteRHI PRIVATE "${CMAKE_BINARY_DIR}/_deps/vulkan_headers-src/include")
    endif()
endif()

kite_target_pch(KiteRHI CORE)

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KiteRHI PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
