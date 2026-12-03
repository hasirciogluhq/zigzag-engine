#pragma once

#if defined(_WIN32)
    #if defined(WORLD_BUILD)
        #define WORLD_API __declspec(dllexport)
    #else
        #define WORLD_API __declspec(dllimport)
    #endif
#else
    #if defined(WORLD_BUILD)
        #define WORLD_API __attribute__((visibility("default")))
    #else
        #define WORLD_API
    #endif
#endif
