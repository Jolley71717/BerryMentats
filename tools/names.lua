-- The plugins' name tables (src/<game>/game/CommonLibNames.h): every game function the game's CommonLib names with an
-- Address Library ID, as `Class::Function` and its ID, so `enginetrace on` and the ini's sProbes can name a function as
-- CommonLib does.
--
--   xmake l tools/names.lua            write both games' tables from lib/commonlibf4 and lib/commonlibsse-ng
--   xmake l tools/names.lua --check    fail if a file checked in differs from what its library gives
--
-- Run it from the repository's root after either submodule moves. Only CommonLib's own names go in: a function is one
-- whose ID CommonLib calls through (a `REL::Relocation<func_t>`).
-- - CommonLibF4: named by the path of its ID in include/RE/IDs.h (RE::ID::Actor::GetLevel gives Actor::GetLevel), or, for
--   an ID written in place (REL::ID(n)), by the function its `decltype(&...)` names.
-- - CommonLibSSE-NG: named by the function its `decltype(&...)` names. Its IDs come in pairs, RELOCATION_ID(1.5's, 1.6's
--   and later's): the second is taken. Where that one changed on the way (AE_CHECK(version, older, newer)) the newer is:
--   1.7.104, the game the plugin is for, is past every version the library names there.
-- Both are GPL-3.0 with the modding exception, as this project is; the generated files say so.

local GAMES = {
    { out = "src/fallout4/game/CommonLibNames.h", lib = "lib/commonlibf4", name = "CommonLibF4",
      url = "https://github.com/Jolley71717/commonlibf4", license = "GPL-3.0-or-later" },
    { out = "src/skyrim/game/CommonLibNames.h", lib = "lib/commonlibsse-ng", name = "CommonLibSSE-NG",
      url = "https://github.com/alandtse/CommonLibSSE-NG", license = "GPL-3.0-or-later" },
}

local function fail(a_why)
    io.stderr:write("names.lua: " .. a_why .. "\n")
    os.exit(1)
end

-- include/RE/IDs.h: `namespace A { namespace B { inline constexpr REL::VariantID Name{ n, n }; } }` under RE::ID, one per
-- line. Of its up to three numbers (1.10.163's, 1.10.984's, 1.11's) the last is 1.11's, the game the plugin is for.
local function read_ids(lib)
    local text = io.readfile(path.join(lib, "include/RE/IDs.h"))
    if not text then
        fail("no " .. lib .. "/include/RE/IDs.h: git submodule update --init lib/commonlibf4")
    end
    local ids = {}
    local stack = {}     -- the namespaces open, by brace
    local pending = nil  -- a namespace named, its brace not yet seen
    for line in text:gmatch("[^\n]+") do
        local ns = line:match("^%s*namespace%s+([%w_:]+)")
        if ns then
            pending = ns
        elseif line:match("^%s*{%s*$") then
            table.insert(stack, pending or "")
            pending = nil
        elseif line:match("^%s*}") then
            table.remove(stack)
        else
            local name, id = line:match("inline%s+constexpr%s+REL::%a*ID%s+([%w_]+)%s*{[%d%s,]-(%d+)%s*}")
            if name then
                local parts = {}
                for i = 2, #stack do  -- the first is RE::ID itself
                    table.insert(parts, stack[i])
                end
                table.insert(parts, name)
                ids[table.concat(parts, "::")] = tonumber(id)
            end
        end
    end
    return ids
end

local function source_files(lib)
    local files = {}
    for _, dir in ipairs({ "include", "src" }) do
        for _, ext in ipairs({ "h", "cpp" }) do
            for _, file in ipairs(os.files(path.join(lib, dir, "**." .. ext))) do
                table.insert(files, file)
            end
        end
    end
    table.sort(files)
    return files
end

-- strings in byte order: Lua's < compares by the locale (strcoll), which could sort the table differently elsewhere
local function bytewise(a, b)
    for i = 1, math.min(#a, #b) do
        local x, y = a:byte(i), b:byte(i)
        if x ~= y then
            return x < y
        end
    end
    return #a < #b
end

local function entries(a_game)
    local skyrim = a_game.name == "CommonLibSSE-NG"
    local ids = skyrim and {} or read_ids(a_game.lib)
    local seen = {}
    local out = {}
    local function add(a_id, a_name)
        if a_id == 0 then
            return  -- IDs.h keeps a name whose ID is not known yet as 0
        end
        if a_id > 0xFFFFFFFF then
            return  -- CommonLibSSE-NG has a few places by their address where an ID goes (5370397616 is 0x14019C3B0)
        end
        local key = a_id .. "\t" .. a_name
        if not seen[key] then
            seen[key] = true
            table.insert(out, { id = a_id, name = a_name })
        end
    end
    for _, file in ipairs(source_files(a_game.lib)) do
        local text = io.readfile(file)
        local at = 1
        while true do
            local s, e = text:find("Relocation<func_t>", at, true)
            if not s then
                break
            end
            at = e + 1
            local open = text:find("{", e, true)
            local close = open and text:find("}", open, true)
            if open and close and close - open < 200 then
                local inside = text:sub(open + 1, close - 1)
                local path_ = inside:match("^%s*RE::ID::([%w_:]+)%s*$") or inside:match("^%s*ID::([%w_:]+)%s*$")
                local id = inside:match("^%s*REL::ID%s*%(%s*(%d+)%s*%)%s*$") or inside:match("^%s*REL::ID%s*{%s*(%d+)%s*}%s*$")
                if skyrim then
                    local pair = inside:match("^%s*RELOCATION_ID(%b())%s*$") or inside:match("^%s*REL::RelocationID(%b())%s*$")
                    if pair then
                        id = pair:match("^%(%s*%d+%s*,%s*(%d+)%s*%)$") or pair:match("^%(%s*%d+%s*,%s*AE_CHECK%(%s*[%w_:]+%s*,%s*%d+%s*,%s*(%d+)%s*%)%s*%)$")
                        if not id then
                            fail("an ID pair this tool can't read in " .. file .. ": " .. inside)
                        end
                    end
                end
                if path_ then
                    if ids[path_] then
                        add(ids[path_], path_)
                    end
                elseif id then
                    -- the function named by the decltype just before: `using func_t = decltype(&Class::Function);`
                    local before = text:sub(math.max(1, s - 300), s)
                    local name = nil
                    for using in before:gmatch("using%s+func_t%s*=%s*([^;]+)") do  -- the last one: another type names nothing
                        name = using:match("^decltype%(%s*&%s*([%w_:]+)")
                    end
                    if name then
                        add(tonumber(id), name)
                    end
                end
            end
        end
    end
    table.sort(out, function(a, b)
        if a.id ~= b.id then
            return a.id < b.id
        end
        return bytewise(a.name, b.name)
    end)
    return out
end

local function render(a_game)
    local commit = os.iorun("git -C " .. a_game.lib .. " rev-parse HEAD"):trim()
    local list = entries(a_game)
    local naming = a_game.name == "CommonLibSSE-NG"
        and { "// Each game function CommonLibSSE-NG calls by an Address Library ID (1.6 and later's), named as CommonLibSSE-NG names it,", "// sorted by ID." }
        or { "// Each game function CommonLibF4 calls by an Address Library ID, named as CommonLibF4 names it (the path of its ID in", "// include/RE/IDs.h, or the function a REL::ID written in place belongs to), sorted by ID." }
    local lines = {
        "#pragma once",
        "",
        "// Generated by tools/names.lua from " .. a_game.name .. " (" .. a_game.lib .. " at " .. commit .. "): don't edit, run it again.",
        naming[1],
        naming[2],
        "//",
        "// " .. a_game.name .. " (" .. a_game.url .. ") is licensed " .. a_game.license .. " WITH the Modding Exception and the",
        "// GPL-3.0 Linking Exception (with Corresponding Source), as this project is (LICENSE, EXCEPTIONS); these names and IDs",
        "// are taken from it under that license.",
        "",
        "#include \"trace/Names.h\"",
        "",
        "#include <array>",
        "",
        "namespace Trace::Names",
        "{",
        "\tinline constexpr std::array<Entry, " .. #list .. "> COMMONLIB{ {",
    }
    for _, e in ipairs(list) do
        table.insert(lines, string.format("\t\t{ %d, \"%s\" },", e.id, e.name))
    end
    table.insert(lines, "\t} };")
    table.insert(lines, "}")
    table.insert(lines, "")
    return table.concat(lines, "\n"), #list
end

function main(...)
    local args = { ... }
    local check = args[1] == "--check"
    for _, game in ipairs(GAMES) do
        local text, count = render(game)
        if check then
            local have = io.readfile(game.out)
            if not have or have:gsub("\r\n", "\n") ~= text then
                fail(game.out .. " is not what " .. game.lib .. " gives: run xmake l tools/names.lua and commit it")
            end
            print(game.out .. ": up to date (" .. count .. " names)")
        else
            io.writefile(game.out, text)
            print(game.out .. ": " .. count .. " names")
        end
    end
end
