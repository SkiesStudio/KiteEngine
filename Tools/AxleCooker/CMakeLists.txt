add_executable(AxleCooker
    src/Main.cpp
)

target_link_libraries(AxleCooker PRIVATE
    Axle::Cooker
    Axle::Core
    Axle::Project
)

if(MSVC)
    target_compile_options(AxleCooker PRIVATE /FS)
endif()

if(WIN32)
    add_custom_command(TARGET AxleCooker POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleCooker>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleCooker>/dxil.dll")
endif()
