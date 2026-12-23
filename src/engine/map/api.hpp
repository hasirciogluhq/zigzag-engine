#pragma once

#if defined(_WIN32)
    #if defined(MAP_BUILD)
        #define MAP_API __declspec(dllexport)
    #else
        #define MAP_API __declspec(dllimport)
    #endif
#else
    #if defined(MAP_BUILD)
        #define MAP_API __attribute__((visibility("default")))
    #else
        #define MAP_API
    #endif
#endif
