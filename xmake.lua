-- The plugin's name: the DLL (NAME.dll), its ini beside it (NAME.ini), the script extender's name for it, and with it its
-- log and its rows file. The same in both games (each loads only its own: F4SE and SKSE look for exports of their own).
-- src/trace/Mark.h's RECEIVER spells it for the C++ and a unit test holds the two equal: a rename changes both, and the
-- README's title.
local NAME = "BerryMentats"

-- the C/C++ runtime is linked statically (/MT, /MTd in debug) into every target and every package (spdlog, CommonLib):
-- a player's PC then needs no Visual C++ Redistributable newer than the game's. Set before the includes so CommonLib's
-- targets get it too; xmake passes the same default to the packages.
set_policy("build.c++.msvc.runtime", "MT")

-- The game this configuration builds for: xmake f --game=fallout4 (the default) or --game=skyrim. Each has its own
-- CommonLib, and the two can't be in one configuration (both name their rules the same), so each is configured on its own;
-- -o build-skyrim, say, keeps both builds.
option("game")
    set_default("fallout4")
    set_showmenu(true)
    set_values("fallout4", "skyrim")
    set_description("The game to build the plugin and the tests for")
option_end()
local SKYRIM = get_config("game") == "skyrim"
local GAME = SKYRIM and "skyrim" or "fallout4"

-- Only the plugin needs a CommonLib (and MSVC); on Linux (tests.yml) the unit tests are built with gcc and the plugin is
-- skipped.
if is_plat("windows") then
    if SKYRIM then
        includes("lib/commonlibsse-ng")
        -- Other defaults for two of its options: no Skyrim VR (it would need the OpenVR headers) and no "patch safety" (it
        -- downloads MinHook). Both can still be given on the xmake f line.
        option("skyrim_vr")
            set_default(false)
        option_end()
        option("skse_patch_safety")
            set_default(false)
        option_end()
    else
        includes("lib/commonlibf4")
    end
end

set_project(NAME)
set_version("0.2.0")
set_license("GPL-3.0")
set_languages("c++23")
set_warnings("allextra")
if not is_plat("windows") then
    -- gcc's -Wextra warns on every aggregate init that leaves fields to their defaults, which the code does on purpose
    -- (MSVC, the plugin's compiler, says nothing)
    add_cxxflags("-Wno-missing-field-initializers")
end

add_rules("mode.debug", "mode.releasedbg")

-- keep the build machine's paths (and so the user name) out of the binaries: __FILE__ loses the project directory, and
-- the .pdb is referred to by name only
if is_plat("windows") then
    add_cxflags("/d1trimfile:" .. os.projectdir():gsub("/", "\\") .. "\\", { force = true })  -- C (Zydis) and C++
    add_ldflags("/PDBALTPATH:%_PDB%", { force = true })
    add_shflags("/PDBALTPATH:%_PDB%", { force = true })
end

-- static analysis: xmake f --analyze=y runs the MSVC analyser on our targets
option("analyze")
    set_default(false)
    set_showmenu(true)
    set_description("Run the MSVC code analyser (/analyze) on our own sources")
option_end()

-- only our own sources are analysed and reported; <...> headers (lib/, spdlog, the SDK) are external
local function analyze()
    if has_config("analyze") and is_plat("windows") then
        add_cxxflags("/analyze", "/analyze:external-", "/external:anglebrackets", "/external:W0", { force = true })
    end
end

-- Zydis (lib/zydis, MIT, a submodule pinned to its v4.1.1 tag, with its own submodule Zycore, MIT): the x64 instruction
-- decoder that sizes and checks a function's first instructions before a probe picked by ID moves them (src/trace/Decode.h).
-- Its decoder only: no encoder, formatter or segment API. Built on every platform, since the unit tests use it too.
target("Zydis")
    set_kind("static")
    set_languages("c11")
    set_warnings("none")  -- not our code
    add_files("lib/zydis/src/Decoder.c", "lib/zydis/src/DecoderData.c", "lib/zydis/src/SharedData.c", "lib/zydis/src/MetaInfo.c",
        "lib/zydis/src/Mnemonic.c", "lib/zydis/src/Register.c", "lib/zydis/src/Utils.c", "lib/zydis/src/Zydis.c")
    add_includedirs("lib/zydis/src")
    add_includedirs("lib/zydis/include", "lib/zydis/dependencies/zycore/include", { public = true })
    add_defines("ZYDIS_STATIC_BUILD", "ZYCORE_STATIC_BUILD", "ZYDIS_DISABLE_ENCODER", "ZYDIS_DISABLE_FORMATTER", "ZYDIS_DISABLE_SEGMENT", { public = true })
target_end()

-- the trace core's game-free half that needs a decoder (src/trace/Decode.cpp): what a probe picked by ID may move, and
-- whose hook a probe stacks on; and the scan for what other DLLs changed (Hooks.cpp). Built on every platform for the
-- unit tests. The game's folder is there for its probe table's header alone.
target("TraceDecode")
    set_kind("static")
    add_deps("Zydis")
    analyze()
    add_files("src/trace/Decode.cpp", "src/trace/Hooks.cpp")
    add_includedirs("src", "src/" .. GAME, { public = true })
target_end()

if is_plat("windows") then
-- the trace core (src/trace, docs/ENGINE-TRACE.md): a library that knows the game only through src/<game>/Game.cpp and
-- its probe table (src/<game>/game), and asks the rest of its Host
target("TraceCore")
    set_kind("static")
    add_deps(SKYRIM and "commonlibsse-ng" or "commonlibf4", "TraceDecode")
    analyze()
    add_files("src/trace/*.cpp|Decode.cpp|Hooks.cpp", "src/" .. GAME .. "/Game.cpp")
    add_headerfiles("src/trace/**.h", "src/" .. GAME .. "/game/**.h")
    add_includedirs("src", "src/" .. GAME, { public = true })  -- its headers as trace/X.h, the game's own as game/X.h
target_end()

-- the plugin, loaded into the game by its script extender
target(NAME)
    if SKYRIM then
        add_rules("commonlibsse-ng.plugin", {
            name = NAME,
            description = "Counts and orders the engine's calls in Skyrim Special Edition",
            options = { address_library = true }
        })
        -- a build never copies itself into a game folder (the library's rule does, when XSE_TES5_GAME_PATH or
        -- XSE_TES5_MODS_PATH is set, and has no switch for it): nothing to install
        on_config(function(target)  -- runs after the rules' own on_config, which add the files
            target:set("installfiles", {})
        end)
    else
        add_rules("commonlibf4.plugin", {
            name = NAME,
            description = "Counts and orders the engine's calls in Fallout 4",
            -- the file's name is the rule's own template's: the rule compiles commonlibf4-plugin.cpp, whatever it was made from
            plugin_template = path.join(os.projectdir(), "src/fallout4/commonlibf4-plugin.cpp.in")
        })
        -- a build never copies itself into a game folder (CommonLib's rule does, when XSE_FO4_GAME_PATH is set)
        set_values("commonlib.plugin.install", false)
    end
    add_deps("TraceCore")
    analyze()
    add_files("src/plugin/**.cpp", "src/" .. GAME .. "/Plugin.cpp")
    add_headerfiles("src/plugin/**.h", "src/" .. GAME .. "/pch.h")
    add_includedirs("src", "src/" .. GAME)
    set_pcxxheader("src/" .. GAME .. "/pch.h")
    add_syslinks("shell32", "ole32")  -- the Documents folder (SHGetKnownFolderPath), for the rows file beside the log
target_end()
end

-- the timing tests, part of UnitTests but optimized, unlike the rest: one prints what the recorder costs, as the plugin's own
-- build has it. A target of its own, without the precompiled header (MSVC ignores /O2 where the header had none).
target("TimingTests")
    set_kind("object")
    analyze()
    add_files("tests/TimingTests.cpp")
    set_optimize("faster")
    add_includedirs("src", "src/" .. GAME, "tests")
target_end()

-- unit tests for the trace core's game-free headers and the plugin's text handling (no game needed). Built by a plain
-- `xmake build`, so whatever runs the tests after a build never runs an old binary. The exit code is the number of
-- failed tests.
target("UnitTests")
    set_kind("binary")
    add_deps("TraceDecode", "TimingTests")
    analyze()
    add_files("tests/*.cpp|TimingTests.cpp", "tests/" .. GAME .. "/**.cpp")
    add_headerfiles("tests/*.h", "tests/" .. GAME .. "/**.h")
    set_optimize("none")
    set_pcxxheader("tests/pch.h")
    add_includedirs("src", "src/" .. GAME, "tests", "tests/" .. GAME)  -- trace/X.h, plugin/Text.h and the game's table: headers with no CommonLib
target_end()
