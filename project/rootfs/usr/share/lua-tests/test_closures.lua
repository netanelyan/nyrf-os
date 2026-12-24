-- closures, upvalues, scopes

local function counter()
    local c = 0
    return function() c = c + 1; return c end
end
local c1, c2 = counter(), counter()
print(c1(), c1(), c1(), c2(), c2())

-- every iteration has a fresh variable
local fs = {}
for i = 1, 5 do fs[i] = function() return i end end
print(fs[1](), fs[3](), fs[5]())
local gs = {}
for _, v in ipairs({ "a", "b", "c" }) do gs[#gs + 1] = function() return v end end
print(gs[1](), gs[2](), gs[3]())
local hs = {}
local j = 1
while j <= 3 do
    local k = j * 10
    hs[j] = function() return k end
    j = j + 1
end
print(hs[1](), hs[2](), hs[3]())
local rs = {}
local r = 0
repeat
    local q = r
    rs[#rs + 1] = function() q = q + 1; return q end
    r = r + 1
until r == 3
print(rs[1](), rs[1](), rs[2](), rs[3]())

-- shared upvalues
local function pair()
    local v = 0
    local function get() return v end
    local function set(x) v = x end
    return get, set
end
local get, set = pair()
set(42)
print(get())
set("changed")
print(get())

-- upvalue of an upvalue
local function outer()
    local x = 1
    return function()
        return function() x = x * 2; return x end
    end
end
local inner = outer()()
print(inner(), inner(), inner())

-- closures over parameters and loop control
local function adder(n) return function(m) return n + m end end
local add5 = adder(5)
print(add5(1), add5(10), adder(-1)(1))
local function compose(f, g) return function(...) return f(g(...)) end end
local inc = function(x) return x + 1 end
local dbl = function(x) return x * 2 end
print(compose(inc, dbl)(5), compose(dbl, inc)(5))

-- goto out of a scope closes its locals
local saved = {}
do
    local i = 1
    ::again::
    local captured = i
    saved[i] = function() return captured end
    i = i + 1
    if i <= 3 then goto again end
end
print(saved[1](), saved[2](), saved[3]())

-- block scopes and shadowing
local x = "outer"
do
    local x = "inner"
    print(x)
end
print(x)
local y = 1
local y = y + 1
print(y)
local function shadow(x) local x = x * 2; return x end
print(shadow(21))

-- recursive local function
local function f(n) if n == 0 then return "done" end return f(n - 1) end
print(f(10))
local g
g = function(n) if n == 0 then return 0 end return n + g(n - 1) end
print(g(100))

-- memoize with a closure
local function memo(fn)
    local cache = {}
    return function(n)
        local v = cache[n]
        if v == nil then v = fn(n); cache[n] = v end
        return v
    end
end
local calls = 0
local slow = memo(function(n) calls = calls + 1; return n * n end)
print(slow(4), slow(4), slow(5), calls)

-- varargs captured
local function bind(...)
    local args = table.pack(...)
    return function() return table.unpack(args, 1, args.n) end
end
print(bind(1, nil, 3)())

-- many closures, collected
local total = 0
for i = 1, 10000 do
    local fn = function() return i end
    total = total + fn()
end
print("closures made", total)

-- string methods through closures
local up = string.upper
print((function(s) return up(s) end)("closure"))

-- environment: _ENV as a local
do
    local _ENV = { print = print, tostring = tostring }
    z = 10
    print(z, tostring(rawget ~= nil))
end
print(z)
local function with_env()
    local _ENV = setmetatable({}, { __index = _G })
    newglobal = "only here"
    return newglobal
end
print(with_env(), newglobal)
