#pragma once

#if defined(_WIN32)
    #if defined(GUI_BUILD)
        #define GUI_API __declspec(dllexport)
    #else
        #define GUI_API __declspec(dllimport)
    #endif
#else
    #if defined(GUI_BUILD)
        #define GUI_API __attribute__((visibility("default")))
    #else
        #define GUI_API
    #endif
#endif
