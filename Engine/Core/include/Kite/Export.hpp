#pragma once

#if defined(_WIN32)
    #if defined(KITE_BUILDING_ENGINE_DLL)
        #define KITE_API __declspec(dllexport)
    #elif defined(KITE_USE_ENGINE_DLL)
        #define KITE_API __declspec(dllimport)
    #else
        #define KITE_API
    #endif
#else
    #if defined(KITE_BUILDING_ENGINE_DLL)
        #define KITE_API __attribute__((visibility("default")))
    #else
        #define KITE_API
    #endif
#endif
