#pragma once

#if defined(_WIN32)
    #if defined(MATERIALS_BUILD)
        #define MATERIALS_API __declspec(dllexport)
    #else
        #define MATERIALS_API __declspec(dllimport)
    #endif
#else
    #if defined(MATERIALS_BUILD)
        #define MATERIALS_API __attribute__((visibility("default")))
    #else
        #define MATERIALS_API
    #endif
#endif
