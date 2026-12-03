#pragma once

#if defined(_WIN32)
    #if defined(FILES_BUILD)
        #define FILES_API __declspec(dllexport)
    #else
        #define FILES_API __declspec(dllimport)
    #endif
#else
    #if defined(FILES_BUILD)
        #define FILES_API __attribute__((visibility("default")))
    #else
        #define FILES_API
    #endif
#endif
