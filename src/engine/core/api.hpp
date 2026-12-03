#pragma once

#if defined(_WIN32)
    #if defined(CORE_BUILD)
        #define CORE_API __declspec(dllexport)
    #else
        #define CORE_API __declspec(dllimport)
    #endif
#else
    #if defined(CORE_BUILD)
        #define CORE_API __attribute__((visibility("default")))
    #else
        #define CORE_API
    #endif
#endif
