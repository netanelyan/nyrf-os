-- errors: pcall, error, xpcall, messages

local function try(f, ...) print(pcall(f, ...)) end

try(function() error("simple") end)
try(function() error("no position", 0) end)
print(pcall(error, "plain"), type(select(2, pcall(error, { code = 42 }))))
try(function() error() end)
try(function() error(nil) end)
try(function() error(123) end)
local function lvl2() error("from caller", 2) end
try(function() lvl2() end)
try(function() assert(false) end)
try(function() assert(nil, "assert message") end)
try(function() assert(1 == 1, "fine") return "passed" end)
print(select("#", assert(1, 2, 3)), assert("v", "m"))

local ok, e = pcall(error, { code = 7 })
print(ok, type(e), e.code)
local ok2, e2 = pcall(error, setmetatable({}, { __tostring = function() return "custom error" end }))
print(ok2, tostring(e2))

-- runtime errors and their messages
try(function() local x; return x.field end)
try(function() return nothing.here end)
try(function() local t = {}; return t.a.b.c end)
try(function() missing() end)
try(function() local t = {}; t.nofunc() end)
try(function() local t = {}; t:nomethod() end)
try(function() return 1 + {} end)
try(function() return "x" + 1 end)
try(function() return 1 .. {} end)
try(function() local s; return "a" .. s end)
try(function() return 1 < "x" end)
try(function() return {} <= {} end)
try(function() return #5 end)
try(function() return -nil end)
try(function() return 10 // 0 end)
try(function() return 10 % 0 end)
try(function() return 1 | 1.5 end)
try(function() return math.huge | 0 end)
try(function() local t = {}; t[nil] = 1 end)
try(function() return string.rep("x", -1) .. string.sub() end)
try(function() return ("x"):bad() end)
try(function() return setmetatable({}, { __index = function() error("in __index") end }).x end)
try(function() for i = 1, 10, 0 do end end)
try(function() for i = {}, 1 do end end)
try(function() return table.concat({ 1, {}, 3 }) end)
try(function() return table.insert({}, 1, 2, 3) end)
try(function() return ipairs() end)
try(function() return tostring() end)
try(function() return setmetatable({}, 1) end)
try(function() return string.char(256) end)
try(function() return math.random(2, 1) end)
try(function() return select(0) end)
try(function() return next({}, 1) end)

-- nested pcall, errors in handlers, rethrow
print(pcall(pcall, error, "inner"))
print(pcall(function() local ok, err = pcall(error, "x"); error("re:" .. err, 0) end))
print(xpcall(function() error("boom") end, function(m) return "handled(" .. m .. ")" end))
print(xpcall(function() return "no error", 2 end, print))
print(xpcall(function(a, b) return a + b end, debug.traceback, 3, 4))
local tb = select(2, xpcall(function() error("traced") end, debug.traceback))
print(tb:match("^[^\n]+"), tb:find("stack traceback:", 1, true) ~= nil)
print(select("#", pcall(function() return 1, 2, 3 end)))

-- error objects pass through untouched
local obj = {}
print(select(2, pcall(error, obj)) == obj)
-- errors in coroutines and their recovery
local co = coroutine.create(function() error("co error") end)
print(coroutine.resume(co))
print(coroutine.status(co))

-- load and syntax errors
local function compiles(...) local f, e = load(...) print(type(f), e) end
compiles("return +")
compiles("x =")
compiles("if true then")
compiles("for i=1,2 do")
compiles("local 1 = 2")
compiles("return 'unterminated")
compiles("return [[unterminated")
compiles("goto missing")
compiles("::l:: ::l::")
compiles("break")
compiles("local x <const> = 1; x = 2")
compiles("local a <foo> = 1")
compiles("return ...")
compiles("function f() return ... end")
compiles("x = }")
compiles("x = 1 1")
compiles("return 0x")
compiles("return 1e")
compiles("return '\\q'")
compiles("return '\\300'")
compiles("(f)")
compiles("f() = 1")
compiles("return", "=named")
compiles("syntax error here", "@file.lua")
local fn, err = load("return 2 + 3")
print(fn(), err)
compiles(function() return nil end)
local pieces = { "return ", "1 ", "+ 41" }
local i = 0
print(load(function() i = i + 1; return pieces[i] end)())
print(pcall(load("error('inside loaded chunk')", "=chunk")))
local env = { x = 5 }
print(load("return x", "env", "t", env)())
print(load("y = 9", "env", "t", env)(), env.y)

-- stack overflow is an error, not a crash
local function rec(n) return 1 + rec(n + 1) end
local ok3, e3 = pcall(rec, 1)
print(ok3, (tostring(e3):gsub("^.-:%d+: ", "")))
local function rec2() local t = setmetatable({}, { __index = function(t, k) return t[k] end }) return t.x end
local ok4 = pcall(rec2)
print("index loop caught", ok4)
print(string.rep("done", 2, " "))
