-- ZIGZAG_SDK: an unpacked SDK, or this repository (then the package builds from source).
add_rules("mode.debug", "mode.release")
set_languages("c++26")
if is_plat("windows") then
    set_runtimes(is_mode("debug") and "MDd" or "MD")
end

add_repositories("zigzag " .. os.getenv("ZIGZAG_SDK"))
add_requires("zigzag-engine")

target("weather")
    set_kind("shared")
    add_rules("@zigzag-engine/module")
    add_files("weather.cpp")
    add_packages("zigzag-engine")

target("sdk_test")
    set_kind("binary")
    add_rules("@zigzag-engine/game")
    add_files("main.cpp")
    add_defines("HAS_WEATHER")
    add_deps("weather", {inherit = false})
    add_packages("zigzag-engine")
    set_values("zigzag.assets", "assets")
    set_values("zigzag.modules", "vars")
