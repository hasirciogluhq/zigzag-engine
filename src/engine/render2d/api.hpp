#pragma once

#if defined(_WIN32)
    #if defined(RENDER2D_BUILD)
        #define RENDER2D_API __declspec(dllexport)
    #else
        #define RENDER2D_API __declspec(dllimport)
    #endif
#else
    #if defined(RENDER2D_BUILD)
        #define RENDER2D_API __attribute__((visibility("default")))
    #else
        #define RENDER2D_API
    #endif
#endif
