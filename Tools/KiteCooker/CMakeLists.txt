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

kite_stage_runtime_dlls(KiteCooker WITH_DXC)
