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
