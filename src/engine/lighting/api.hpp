#pragma once

#if defined(_WIN32)
    #if defined(LIGHTING_BUILD)
        #define LIGHTING_API __declspec(dllexport)
    #else
        #define LIGHTING_API __declspec(dllimport)
    #endif
#else
    #if defined(LIGHTING_BUILD)
        #define LIGHTING_API __attribute__((visibility("default")))
    #else
        #define LIGHTING_API
    #endif
#endif
