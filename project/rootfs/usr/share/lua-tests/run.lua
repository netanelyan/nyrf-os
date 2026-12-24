-- run.lua: nyrf's Lua tests.
--
--   lua /usr/share/lua-tests/run.lua            every test, against its .out
--   lua run.lua test_strings                    one of them
--   lua run.lua --generate                      write the .out files (run under the real Lua 5.4)
--
-- Each test_NAME.lua beside this file prints what it finds; its print and
-- io.write are caught here, and every line is compared with the same line
-- of test_NAME.out, which the reference interpreter wrote. A line is one
-- check: the counts are lines that match out of lines expected.

local dir = (arg and arg[0] and arg[0]:match("^(.*)/[^/]*$")) or "."

local tests = {
    "test_basic", "test_control", "test_closures", "test_tables", "test_strings", "test_patterns",
    "test_format", "test_meta", "test_errors", "test_coroutines", "test_math", "test_lib", "test_programs",
}

-- Under the reference interpreter, a stand-in for nyrf's own module.
if not nyrf then
    nyrf = { getkey = function() end, termsize = function() return 80, 24 end, sleep = function() end,
             KEY_UP = 0x100, KEY_DOWN = 0x101, KEY_LEFT = 0x102, KEY_RIGHT = 0x103 }
end

local generate = false
local only = {}
for _, a in ipairs(arg or {}) do
    if a == "--generate" then generate = true else only[#only + 1] = a end
end
if #only > 0 then tests = only end

local function read_file(path)
    local f = io.open(path, "r")
    if not f then return nil end
    local s = f:read("a")
    f:close()
    return s
end

local function lines_of(s)
    local t = {}
    for line in (s .. (s:sub(-1) == "\n" and "" or "\n")):gmatch("(.-)\n") do t[#t + 1] = line end
    return t
end

-- What io.write would write: floats as "%.14g", unlike tostring.
local function wstr(v)
    if math.type(v) == "float" then return string.format("%.14g", v) end
    return tostring(v)
end

local function run(name)
    local out = {}
    local env = setmetatable({}, { __index = _G })
    env._G = env
    env.print = function(...)
        local n = select("#", ...)
        local t = {}
        for i = 1, n do t[i] = tostring((select(i, ...))) end
        out[#out + 1] = table.concat(t, "\t") .. "\n"
    end
    local cio = setmetatable({}, { __index = io })
    cio.write = function(...)
        for i = 1, select("#", ...) do out[#out + 1] = wstr((select(i, ...))) end
        return cio
    end
    env.io = cio
    local src = read_file(dir .. "/" .. name .. ".lua")
    if not src then return nil, "no such test" end
    local chunk, err = load(src, "@" .. name .. ".lua", "t", env)
    if not chunk then
        out[#out + 1] = "LOAD ERROR: " .. tostring(err) .. "\n"
    else
        local ok, e = pcall(chunk)
        if not ok then out[#out + 1] = "ERROR: " .. tostring(e) .. "\n" end
    end
    return table.concat(out)
end

local passed, total, failed_files = 0, 0, 0
for _, name in ipairs(tests) do
    local got, err = run(name)
    if not got then
        print(name .. ": " .. err)
        failed_files = failed_files + 1
    elseif generate then
        local f = assert(io.open(dir .. "/" .. name .. ".out", "w"))
        f:write(got)
        f:close()
        print(name .. ": " .. #lines_of(got) .. " lines written")
    else
        local want = read_file(dir .. "/" .. name .. ".out")
        if not want then
            print(name .. ": no .out file")
            failed_files = failed_files + 1
        else
            local w, g = lines_of(want), lines_of(got)
            local ok, shown = 0, 0
            for i = 1, #w do
                if g[i] == w[i] then
                    ok = ok + 1
                elseif shown < 3 then
                    shown = shown + 1
                    print(string.format("  %s line %d:\n    want: %s\n    got:  %s", name, i, w[i], tostring(g[i])))
                end
            end
            if #g > #w then
                print(string.format("  %s: %d lines more than expected", name, #g - #w))
            end
            print(string.format("%-16s %4d/%-4d %s", name .. ":", ok, #w, ok == #w and #g == #w and "ok" or "FAILED"))
            passed, total = passed + ok, total + #w
            if ok ~= #w or #g ~= #w then failed_files = failed_files + 1 end
        end
    end
end
if not generate then
    print(string.format("lua tests: %d/%d passed (%d of %d files clean)", passed, total, #tests - failed_files, #tests))
end
