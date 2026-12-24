-- os, io, load, require, select and friends

-- os.date and os.time, in UTC so the same everywhere
local t0 = 1735000000 -- 2024-12-24 00:26:40 UTC
print(os.date("!%Y-%m-%d %H:%M:%S", t0))
print(os.date("!%A %B %d %j %w %y %p %I", t0))
print(os.date("!%x %X %D %F %T %%", t0))
local tt = os.date("!*t", t0)
print(tt.year, tt.month, tt.day, tt.hour, tt.min, tt.sec, tt.wday, tt.yday, tt.isdst)
print(os.date("!%Y-%m-%d", 0), os.date("!%Y-%m-%d", 86400 * 365), os.date("!%Y-%m-%d", 951782400))
print(os.date("!%H:%M", 3600 * 13 + 60 * 7), os.date("!%c", 0))
print(type(os.time()), type(os.clock()), os.clock() >= 0, os.difftime(10, 4))
print(math.type(os.time()), os.time() > 1700000000)
print(pcall(os.date, "%Ez"))
print(os.getenv("THIS_IS_NOT_SET_ANYWHERE"))

-- io: write a file, read it back every way
local name = os.tmpname()
local f = assert(io.open(name, "w"))
print(io.type(f), io.type(io.stdout), io.type(42))
f:write("line one\n", "line two\n", 3, " ", 4.5, "\n", "last line without newline")
f:close()
print(io.type(f))
local r = assert(io.open(name, "r"))
print(r:read("l"))
print(r:read("L"))
print(r:read("n", "n"))
print(r:read("l"))
print(r:read("a"))
print(r:read("a"), r:read("l"), r:read(0))
r:close()
local lines = {}
for line in io.lines(name) do lines[#lines + 1] = line end
print(#lines, lines[1], lines[4])
local rf = io.open(name)
local chunks = {}
for c in rf:lines(5) do chunks[#chunks + 1] = c end
rf:close()
print(#chunks, chunks[1], chunks[2])
local rf2 = io.open(name)
print(rf2:read(4), rf2:seek("cur"), rf2:seek("set", 5), rf2:read(3), rf2:seek("end"))
rf2:close()
local a = assert(io.open(name, "a"))
a:write("\nappended")
a:close()
local fh = io.open(name)
local all = fh:read("a")
fh:close()
print(#all, all:sub(-8))
print(pcall(f.read, f))
print(io.open("/no/such/dir/file.txt"))
print(pcall(io.lines, "/no/such/file"))
print(pcall(io.open, name, "rw"))
print(os.remove(name), io.open(name) == nil)
print((os.remove(name)), select(3, os.remove(name)))
local n2 = os.tmpname()
assert(io.open(n2, "w")):close()
local n3 = n2 .. ".renamed"
print(os.rename(n2, n3), io.open(n2), io.open(n3) ~= nil)
os.remove(n3)

-- tostring of files
local tf = io.open(os.tmpname(), "w")
print(tostring(tf):match("^file %(") ~= nil)
tf:close()
print(tostring(tf))

-- select, type, tostring
print(select("#"), select("#", nil, nil), select(2, "a", "b", "c"), select(-2, "a", "b", "c"))
print(pcall(select, -5, 1))
print(type(_G), _G._G == _G, type(_VERSION), _VERSION)

-- load with environments
local env = {}
local chunk = load("a = 1; b = a + 1; return a + b", "chunk", "t", env)
print(chunk(), env.a, env.b, a)
local g = load("return ...")
print(g(1, 2, 3))
local counter = 0
local reader = load(function()
    counter = counter + 1
    return ({ "return ", "'from ", "reader'" })[counter]
end)
print(reader())
print(pcall(load, "return 1", "x", "b"))
print(load("return 1", "x", "b"))
print(dofile == nil, loadfile == nil)

-- require: a module from a file
local modname = "nyrf_test_mod"
local modpath = "/tmp/" .. modname .. ".lua"
local mf = io.open(modpath, "w")
mf:write("local M = {}\nfunction M.hello() return 'hello from module' end\nM.loaded_as = ...\nreturn M\n")
mf:close()
package.path = "/tmp/?.lua;" .. package.path
local m = require(modname)
print(m.hello(), m.loaded_as, require(modname) == m, package.loaded[modname] == m)
print((select(2, pcall(require, "surely_not_a_module")):match("^[^\n]*")))
os.remove(modpath)
package.preload.virtual = function(name) return { name = name } end
print(require("virtual").name)
print(type(package.path), type(package.loaded), type(package.preload), package.searchpath("nothing_here", "./?.x"))

-- collectgarbage
print(type(collectgarbage("count")), collectgarbage("collect"), type(collectgarbage("step")), collectgarbage("isrunning"))
local before = collectgarbage("count")
do local junk = {}; for i = 1, 10000 do junk[i] = { i } end end
collectgarbage()
print("collected", collectgarbage("count") < before + 1000)

-- string.byte/char round trip of all bytes
local bytes = {}
for i = 0, 255 do bytes[#bytes + 1] = string.char(i) end
local all256 = table.concat(bytes)
local okb = #all256 == 256
for i = 0, 255 do if all256:byte(i + 1) ~= i then okb = false end end
print("all bytes", okb)

-- the nyrf module is there
print(type(nyrf), type(nyrf.getkey), type(nyrf.termsize), nyrf.KEY_UP, nyrf.KEY_LEFT)
