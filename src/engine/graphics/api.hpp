#pragma once

#if defined(_WIN32)
    #if defined(GRAPHICS_BUILD)
        #define GRAPHICS_API __declspec(dllexport)
    #else
        #define GRAPHICS_API __declspec(dllimport)
    #endif
#else
    #if defined(GRAPHICS_BUILD)
        #define GRAPHICS_API __attribute__((visibility("default")))
    #else
        #define GRAPHICS_API
    #endif
#endif
