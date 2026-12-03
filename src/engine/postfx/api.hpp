#pragma once

#if defined(_WIN32)
    #if defined(POSTFX_BUILD)
        #define POSTFX_API __declspec(dllexport)
    #else
        #define POSTFX_API __declspec(dllimport)
    #endif
#else
    #if defined(POSTFX_BUILD)
        #define POSTFX_API __attribute__((visibility("default")))
    #else
        #define POSTFX_API
    #endif
#endif
