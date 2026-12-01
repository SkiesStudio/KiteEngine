add_library(KiteCore STATIC
    src/IllegalCoreDependency.cpp
)
target_link_libraries(KiteCore
    PUBLIC
        Kite::Scene
        Kite::UI
)
