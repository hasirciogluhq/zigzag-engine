#pragma once

#if defined(_WIN32)
    #if defined(TEXT_BUILD)
        #define TEXT_API __declspec(dllexport)
    #else
        #define TEXT_API __declspec(dllimport)
    #endif
#else
    #if defined(TEXT_BUILD)
        #define TEXT_API __attribute__((visibility("default")))
    #else
        #define TEXT_API
    #endif
#endif
