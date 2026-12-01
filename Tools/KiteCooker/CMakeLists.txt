add_executable(KiteCooker
    src/Main.cpp
)

target_link_libraries(KiteCooker PRIVATE
    Kite::Cooker
    Kite::Core
    Kite::Project
)

if(MSVC)
    target_compile_options(KiteCooker PRIVATE /FS)
endif()

if(WIN32)
    add_custom_command(TARGET KiteCooker POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteCooker>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteCooker>/dxil.dll")
endif()
