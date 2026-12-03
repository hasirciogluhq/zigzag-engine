#pragma once

#if defined(_WIN32)
    #if defined(DRAW2D_BUILD)
        #define DRAW2D_API __declspec(dllexport)
    #else
        #define DRAW2D_API __declspec(dllimport)
    #endif
#else
    #if defined(DRAW2D_BUILD)
        #define DRAW2D_API __attribute__((visibility("default")))
    #else
        #define DRAW2D_API
    #endif
#endif
