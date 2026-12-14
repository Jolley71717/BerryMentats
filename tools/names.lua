-- The plugin's name table (src/trace/CommonLibNames.h): every game function CommonLibF4 names with an Address Library ID,
-- as `Class::Function` and its ID, so `enginetrace on` and the ini's sProbes can name a function as CommonLibF4 does.
--
--   xmake l tools/names.lua            write src/trace/CommonLibNames.h from lib/commonlibf4
--   xmake l tools/names.lua --check    fail if the file checked in differs from what lib/commonlibf4 gives
--
-- Run it from the repository's root after the CommonLibF4 submodule moves. Only CommonLibF4's own names go in: a function
-- is one whose ID CommonLibF4 calls through (a `REL::Relocation<func_t>`), named by the path of its ID in
-- include/RE/IDs.h (RE::ID::Actor::GetLevel gives Actor::GetLevel), or, for an ID written in place (REL::ID(n)), by the
-- function its `decltype(&...)` names. CommonLibF4 is GPL-3.0-or-later with the modding exception, as this project is;
-- the generated file says so.

local OUT = "src/trace/CommonLibNames.h"
local LIB = "lib/commonlibf4"

local function fail(a_why)
    io.stderr:write("names.lua: " .. a_why .. "\n")
    os.exit(1)
end

-- include/RE/IDs.h: `namespace A { namespace B { inline constexpr REL::ID Name{ n }; } }` under RE::ID, one per line.
local function read_ids()
    local text = io.readfile(path.join(LIB, "include/RE/IDs.h"))
    if not text then
        fail("no " .. LIB .. "/include/RE/IDs.h: git submodule update --init lib/commonlibf4")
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
            local name, id = line:match("inline%s+constexpr%s+REL::ID%s+([%w_]+)%s*{%s*(%d+)%s*}")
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

local function source_files()
    local files = {}
    for _, dir in ipairs({ "include", "src" }) do
        for _, ext in ipairs({ "h", "cpp" }) do
            for _, file in ipairs(os.files(path.join(LIB, dir, "**." .. ext))) do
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

local function entries()
    local ids = read_ids()
    local seen = {}
    local out = {}
    local function add(a_id, a_name)
        if a_id == 0 then
            return  -- IDs.h keeps a name whose ID is not known yet as 0
        end
        local key = a_id .. "\t" .. a_name
        if not seen[key] then
            seen[key] = true
            table.insert(out, { id = a_id, name = a_name })
        end
    end
    for _, file in ipairs(source_files()) do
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
                if path_ then
                    if ids[path_] then
                        add(ids[path_], path_)
                    end
                elseif id then
                    -- the function named by the decltype just before: `using func_t = decltype(&Class::Function);`
                    local before = text:sub(math.max(1, s - 300), s)
                    local name = nil
                    for n in before:gmatch("decltype%(%s*&%s*([%w_:]+)%s*%)") do
                        name = n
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

local function render()
    local commit = os.iorun("git -C " .. LIB .. " rev-parse HEAD"):trim()
    local list = entries()
    local lines = {
        "#pragma once",
        "",
        "// Generated by tools/names.lua from CommonLibF4 (lib/commonlibf4 at " .. commit .. "): don't edit, run it again.",
        "// Each game function CommonLibF4 calls by an Address Library ID, named as CommonLibF4 names it (the path of its ID in",
        "// include/RE/IDs.h, or the function a REL::ID written in place belongs to), sorted by ID.",
        "//",
        "// CommonLibF4 (https://github.com/libxse/commonlibf4) is licensed GPL-3.0-or-later WITH the Modding Exception and the",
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
    local text, count = render()
    if check then
        local have = io.readfile(OUT)
        if not have or have:gsub("\r\n", "\n") ~= text then
            fail(OUT .. " is not what lib/commonlibf4 gives: run xmake l tools/names.lua and commit it")
        end
        print(OUT .. ": up to date (" .. count .. " names)")
        return
    end
    io.writefile(OUT, text)
    print(OUT .. ": " .. count .. " names")
end
