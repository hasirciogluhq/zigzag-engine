#pragma once

#if defined(_WIN32)
    #if defined(PHYSICS2D_BUILD)
        #define PHYSICS2D_API __declspec(dllexport)
    #else
        #define PHYSICS2D_API __declspec(dllimport)
    #endif
#else
    #if defined(PHYSICS2D_BUILD)
        #define PHYSICS2D_API __attribute__((visibility("default")))
    #else
        #define PHYSICS2D_API
    #endif
#endif
