-- The plugin's name: the DLL (NAME.dll), its ini beside it (NAME.ini), F4SE's name for it, and with it its log and its
-- rows file. src/trace/Mark.h's RECEIVER spells it for the C++ and a unit test holds the two equal: a rename changes
-- both, and the README's title.
local NAME = "BerryMentats"

-- the C/C++ runtime is linked statically (/MT, /MTd in debug) into every target and every package (spdlog, CommonLibF4):
-- a player's PC then needs no Visual C++ Redistributable newer than the game's. Set before the includes so CommonLibF4's
-- targets get it too; xmake passes the same default to the packages.
set_policy("build.c++.msvc.runtime", "MT")

-- Only the plugin needs CommonLibF4 (and MSVC); on Linux (tests.yml) the unit tests are built with gcc and the plugin is
-- skipped.
if is_plat("windows") then
    includes("lib/commonlibf4")
end

set_project(NAME)
set_version("0.1.0")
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
-- whose hook a probe stacks on. Built on every platform for the unit tests.
target("TraceDecode")
    set_kind("static")
    add_deps("Zydis")
    analyze()
    add_files("src/trace/Decode.cpp")
    add_includedirs("src", { public = true })
target_end()

if is_plat("windows") then
-- the trace core (src/trace, docs/ENGINE-TRACE.md): a library that knows the game only through CommonLibF4 and asks
-- the rest of its Host
target("TraceCore")
    set_kind("static")
    add_deps("commonlibf4", "TraceDecode")
    analyze()
    add_files("src/trace/Trace.cpp")
    add_headerfiles("src/trace/**.h")
    add_includedirs("src", { public = true })  -- its headers as trace/X.h
target_end()

-- the plugin, loaded into the game by F4SE
target(NAME)
    add_rules("commonlibf4.plugin", {
        name = NAME,
        description = "Counts and orders the engine's calls in Fallout 4"
    })
    -- a build never copies itself into a game folder (CommonLib's rule does, when XSE_FO4_GAME_PATH is set)
    set_values("commonlib.plugin.install", false)
    add_deps("TraceCore")
    analyze()
    add_files("src/plugin/**.cpp")
    add_headerfiles("src/plugin/**.h")
    add_includedirs("src")
    set_pcxxheader("src/plugin/pch.h")
    add_syslinks("shell32", "ole32")  -- the Documents folder (SHGetKnownFolderPath), for the rows file beside the log
target_end()
end

-- unit tests for the trace core's game-free headers and the plugin's text handling (no game needed). Built by a plain
-- `xmake build`, so whatever runs the tests after a build never runs an old binary. The exit code is the number of
-- failed tests.
target("UnitTests")
    set_kind("binary")
    add_deps("TraceDecode")
    analyze()
    add_files("tests/**.cpp")
    add_headerfiles("tests/**.h")
    set_optimize("none")
    set_pcxxheader("tests/pch.h")
    add_includedirs("src")  -- trace/X.h and plugin/Text.h: headers with no game dependency
target_end()
