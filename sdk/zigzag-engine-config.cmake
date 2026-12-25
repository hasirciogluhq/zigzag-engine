# CMake package of the zigzag engine SDK (docs/sdk.md):
#
#   find_package(zigzag-engine REQUIRED)          # CMAKE_PREFIX_PATH = the unpacked SDK
#   target_link_libraries(mygame PRIVATE zigzag::engine)
#   zigzag_deploy(mygame MODULES physics audio ASSETS assets)
#
# Targets: zigzag::engine (everything), zigzag::host, zigzag::interface (static), zigzag::core (shared).
cmake_minimum_required(VERSION 3.25)

get_filename_component(ZIGZAG_ENGINE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include("${CMAKE_CURRENT_LIST_DIR}/zigzag-engine-modules.cmake")

if(NOT TARGET zigzag::engine)
    add_library(zigzag::core SHARED IMPORTED)
    add_library(zigzag::interface STATIC IMPORTED)
    add_library(zigzag::host STATIC IMPORTED)
    add_library(zigzag::engine INTERFACE IMPORTED)

    set_target_properties(zigzag::core zigzag::interface zigzag::host PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${ZIGZAG_ENGINE_ROOT}/include")
    if(MSVC)  # CMake knows no C++26 for MSVC yet
        target_compile_options(zigzag::engine INTERFACE /std:c++latest)
    else()
        target_compile_features(zigzag::engine INTERFACE cxx_std_26)
    endif()
    if(WIN32)
        set_target_properties(zigzag::core PROPERTIES
            IMPORTED_LOCATION "${ZIGZAG_ENGINE_ROOT}/bin/core.dll"
            IMPORTED_IMPLIB "${ZIGZAG_ENGINE_ROOT}/lib/core.lib")
        foreach(name interface host)
            set_target_properties(zigzag::${name} PROPERTIES IMPORTED_LOCATION "${ZIGZAG_ENGINE_ROOT}/lib/${name}.lib")
        endforeach()
        if(EXISTS "${ZIGZAG_ENGINE_ROOT}/debug/bin/core.dll")
            set_target_properties(zigzag::core PROPERTIES
                IMPORTED_LOCATION_DEBUG "${ZIGZAG_ENGINE_ROOT}/debug/bin/core.dll"
                IMPORTED_IMPLIB_DEBUG "${ZIGZAG_ENGINE_ROOT}/debug/lib/core.lib")
            foreach(name interface host)
                set_target_properties(zigzag::${name} PROPERTIES IMPORTED_LOCATION_DEBUG "${ZIGZAG_ENGINE_ROOT}/debug/lib/${name}.lib")
            endforeach()
        endif()
        target_compile_options(zigzag::engine INTERFACE $<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/utf-8>)
    else()
        set_target_properties(zigzag::core PROPERTIES
            IMPORTED_LOCATION "${ZIGZAG_ENGINE_ROOT}/lib/${CMAKE_SHARED_LIBRARY_PREFIX}core${CMAKE_SHARED_LIBRARY_SUFFIX}")
        foreach(name interface host)
            set_target_properties(zigzag::${name} PROPERTIES IMPORTED_LOCATION "${ZIGZAG_ENGINE_ROOT}/lib/lib${name}.a")
        endforeach()
        target_link_libraries(zigzag::interface INTERFACE ${CMAKE_DL_LIBS})
        if(NOT APPLE)
            target_link_libraries(zigzag::interface INTERFACE pthread)
        endif()
    endif()
    target_link_libraries(zigzag::host INTERFACE zigzag::interface zigzag::core)
    target_link_libraries(zigzag::engine INTERFACE zigzag::host)
endif()

# zigzag_deploy(<executable> [MODULES <name>...] [ASSETS <folder>...])
# Puts what the program needs at run time next to it, the way mountGameFiles() expects it: engine/ (the modules),
# engine.pack (shaders and fonts) and, with ASSETS, <executable>.pack. Without MODULES every module is copied; with it the
# named ones and what they need.
function(zigzag_deploy target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "MODULES;ASSETS")

    set(wanted ${ZIGZAG_ENGINE_MODULES})
    if(arg_MODULES)
        set(wanted "")
        set(queue ${_zigzag_always} compression ${arg_MODULES})
        while(queue)
            list(POP_FRONT queue name)
            if(NOT name IN_LIST ZIGZAG_ENGINE_MODULES)
                message(FATAL_ERROR "zigzag_deploy: this SDK has no module '${name}' (it has: ${ZIGZAG_ENGINE_MODULES})")
            endif()
            if(NOT name IN_LIST wanted)
                list(APPEND wanted ${name})
                list(APPEND queue ${_zigzag_needs_${name}})
            endif()
        endwhile()
    endif()
    set(unwanted ${ZIGZAG_ENGINE_MODULES})
    list(REMOVE_ITEM unwanted ${wanted})

    set(root "${ZIGZAG_ENGINE_ROOT}")
    set(tool "${root}/bin/zigzag_pack${CMAKE_EXECUTABLE_SUFFIX}")
    set(outdir "$<TARGET_FILE_DIR:${target}>")
    if(WIN32)
        set(flavour "$<$<AND:$<CONFIG:Debug>,$<BOOL:$<TARGET_PROPERTY:zigzag::core,IMPORTED_LOCATION_DEBUG>>>:/debug>")
        file(GLOB libraries RELATIVE "${root}/bin" "${root}/bin/*.dll")
        set(folder "${root}${flavour}/bin")
    else()
        file(GLOB libraries RELATIVE "${root}/lib" "${root}/lib/*.so" "${root}/lib/*.so.*" "${root}/lib/*.dylib")
        set(folder "${root}/lib")
        set(origin "$<IF:$<PLATFORM_ID:Darwin>,@executable_path,$ORIGIN>")
        set_property(TARGET ${target} APPEND PROPERTY BUILD_RPATH "${origin}/engine")
        set_property(TARGET ${target} APPEND PROPERTY INSTALL_RPATH "${origin}/engine")
    endif()
    set(files "")
    foreach(library IN LISTS libraries)
        string(REGEX REPLACE "^lib|\\.(dll|so|dylib).*$" "" name "${library}")
        if(NOT name IN_LIST unwanted)
            list(APPEND files "${folder}/${library}")
        endif()
    endforeach()

    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${outdir}/engine"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${files} "${outdir}/engine"
        COMMAND "${tool}" build "${outdir}/engine.pack" "${root}/assets"
        VERBATIM)
    if(WIN32)
        # core.dll is linked, so Windows looks for it next to the executable.
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${folder}/core.dll" "${outdir}" VERBATIM)
    endif()
    if(arg_ASSETS)
        list(TRANSFORM arg_ASSETS PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/" REGEX "^[^/:]+(/|$)")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND "${tool}" build "${outdir}/${target}.pack" ${arg_ASSETS} --exclude .DS_Store --exclude Thumbs.db VERBATIM)
    endif()
endfunction()
