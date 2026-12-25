-- A module of the game's own: a shared library behind an interface, built like the engine's (docs/sdk.md).
--
--   target("weather")
--       add_rules("@zigzag-engine/module")
--       add_files("src/weather/*.cpp")        -- one file has ZIGZAG_EXPOSE_INTERFACE and ZIGZAG_EXPORT_MODULE()
--       add_packages("zigzag-engine")
--
-- An executable with the rule "game" and add_deps("weather", {inherit = false}) gets it copied into engine/, where
-- CHost::get("weather", ...) finds it.
rule("module")
    on_config(function (target)
        target:set("kind", "shared")
        target:set("values", "zigzag.module", true)
        target:add("defines", target:name():upper() .. "_BUILD")
        target:add("rpathdirs", "@loader_path")
        if target:is_plat("windows") then
            target:set("prefixname", "")  -- weather.dll; elsewhere libweather.dylib / libweather.so
        else
            target:add("cxflags", "-fvisibility=hidden")
        end
    end)
rule_end()
