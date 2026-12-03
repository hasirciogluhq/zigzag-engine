#pragma once

#if defined(_WIN32)
    #if defined(VISIBILITY_BUILD)
        #define VISIBILITY_API __declspec(dllexport)
    #else
        #define VISIBILITY_API __declspec(dllimport)
    #endif
#else
    #if defined(VISIBILITY_BUILD)
        #define VISIBILITY_API __attribute__((visibility("default")))
    #else
        #define VISIBILITY_API
    #endif
#endif
