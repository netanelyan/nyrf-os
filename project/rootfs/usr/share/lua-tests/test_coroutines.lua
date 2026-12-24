-- coroutines

local co = coroutine.create(function(a, b)
    print("start", a, b)
    local c = coroutine.yield(a + b)
    print("got", c)
    local d, e = coroutine.yield(c * 2)
    print("got", d, e)
    return "end", d + e
end)
print(coroutine.status(co))
print(coroutine.resume(co, 1, 2))
print(coroutine.status(co))
print(coroutine.resume(co, 10))
print(coroutine.resume(co, 3, 4))
print(coroutine.status(co))
print(coroutine.resume(co))

-- generators with wrap
local function range(n)
    return coroutine.wrap(function() for i = 1, n do coroutine.yield(i) end end)
end
local s = {}
for i in range(5) do s[#s + 1] = i end
print(table.concat(s, " "))

local function permgen(a, n)
    n = n or #a
    if n <= 1 then coroutine.yield(a) else
        for i = 1, n do
            a[n], a[i] = a[i], a[n]
            permgen(a, n - 1)
            a[n], a[i] = a[i], a[n]
        end
    end
end
local perms = {}
for p in coroutine.wrap(function() permgen({ 1, 2, 3 }) end) do perms[#perms + 1] = table.concat(p) end
print(#perms, table.concat(perms, " "))

-- producer and consumer
local function producer()
    return coroutine.create(function()
        for _, item in ipairs({ "a", "b", "c" }) do coroutine.yield(item) end
        return nil
    end)
end
local p = producer()
local got = {}
while true do
    local _, item = coroutine.resume(p)
    if item == nil then break end
    got[#got + 1] = item
end
print(table.concat(got, ","), coroutine.status(p))

-- running, isyieldable, status from inside
print(coroutine.isyieldable(), select(2, coroutine.running()))
local inner = coroutine.create(function()
    local me, ismain = coroutine.running()
    print("inside", coroutine.status(me), ismain, coroutine.isyieldable())
end)
coroutine.resume(inner)
print(coroutine.status(inner))

-- normal status: a coroutine that resumed another
local outer
outer = coroutine.create(function()
    local sub = coroutine.create(function() return coroutine.status(outer) end)
    return coroutine.resume(sub)
end)
print(coroutine.resume(outer))

-- yield across pcall and metamethods (and, here but not in the reference
-- Lua, across table.sort's comparison and gsub's function too)
local c2 = coroutine.wrap(function()
    local ok, v = pcall(function() local x = coroutine.yield("in pcall"); return x * 2 end)
    coroutine.yield(tostring(ok) .. " " .. v)
    local t = setmetatable({}, { __index = function(_, k) return coroutine.yield("in __index " .. k) end })
    coroutine.yield("index gave " .. t.key)
    local ok2, err = pcall(function() coroutine.yield("yield in pcall again") error("after yield") end)
    return tostring(ok2) .. " " .. err:gsub("^.-:%d+: ", "")
end)
print(c2())
print(c2(21))
print(c2())
print(c2("value"))
print(c2())
print(c2())

-- errors
local bad = coroutine.create(function() local x = nil; return x.y end)
local ok, err = coroutine.resume(bad)
print(ok, err)
print(coroutine.resume(bad))
print(coroutine.resume(coroutine.running()))
print(pcall(coroutine.yield, 1))
local w = coroutine.wrap(function() error("wrapped error") end)
print(pcall(w))
local wdead = coroutine.wrap(function() return 1 end)
wdead()
print(pcall(wdead))
print(pcall(coroutine.resume, 1))

-- close
local cl = coroutine.create(function() coroutine.yield() end)
coroutine.resume(cl)
print(coroutine.close(cl), coroutine.status(cl))
local cle = coroutine.create(function() error("oops") end)
coroutine.resume(cle)
print(coroutine.close(cle))

-- many coroutines, each finished
local total = 0
for i = 1, 500 do
    local g = coroutine.wrap(function(x) local y = coroutine.yield(x + 1); return y * 2 end)
    total = total + g(i) + g(1)
end
print("500 coroutines", total)

-- a long-lived one yielding many times
local counter = coroutine.wrap(function() local n = 0; while true do n = n + 1; coroutine.yield(n) end end)
local last
for _ = 1, 10000 do last = counter() end
print("yields", last)

-- passing values both ways
local echo = coroutine.create(function(...)
    local args = { ... }
    while true do args = { coroutine.yield(table.unpack(args)) } end
end)
print(coroutine.resume(echo, 1, 2, 3))
print(coroutine.resume(echo))
print(coroutine.resume(echo, "x", nil, "z"))

-- recursion inside a coroutine
local deep = coroutine.wrap(function()
    local function r(n) if n == 0 then return 0 end return 1 + r(n - 1) end
    return r(5000)
end)
print("deep in coroutine", deep())
