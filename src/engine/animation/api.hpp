#pragma once

#if defined(_WIN32)
    #if defined(ANIMATION_BUILD)
        #define ANIMATION_API __declspec(dllexport)
    #else
        #define ANIMATION_API __declspec(dllimport)
    #endif
#else
    #if defined(ANIMATION_BUILD)
        #define ANIMATION_API __attribute__((visibility("default")))
    #else
        #define ANIMATION_API
    #endif
#endif
