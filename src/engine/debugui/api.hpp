#pragma once

#if defined(_WIN32)
    #if defined(DEBUGUI_BUILD)
        #define DEBUGUI_API __declspec(dllexport)
    #else
        #define DEBUGUI_API __declspec(dllimport)
    #endif
#else
    #if defined(DEBUGUI_BUILD)
        #define DEBUGUI_API __attribute__((visibility("default")))
    #else
        #define DEBUGUI_API
    #endif
#endif
