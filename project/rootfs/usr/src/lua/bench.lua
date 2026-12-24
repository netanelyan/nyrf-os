-- bench.lua: how fast this Lua is at the usual things, timed with os.clock.
--   lua /usr/src/lua/bench.lua

local function time(name, f)
    local t0 = os.clock()
    local r = f()
    local dt = os.clock() - t0
    print(string.format("%-34s %8.3f s   %s", name, dt, tostring(r)))
end

time("fib(25), recursive", function()
    local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end
    return fib(25)
end)

time("a loop of 1e6 additions", function()
    local s = 0
    for i = 1, 1000000 do s = s + i end
    return s
end)

time("a while loop of 1e6", function()
    local i, s = 0, 0
    while i < 1000000 do i = i + 1; s = s + i % 7 end
    return s
end)

time("a table of 100k elements", function()
    local t = {}
    for i = 1, 100000 do t[#t + 1] = i * 2 end
    return #t
end)

time("a table of 100k string keys", function()
    local t = {}
    for i = 1, 100000 do t["k" .. i] = i end
    local n = 0
    for _ in pairs(t) do n = n + 1 end
    return n
end)

time("20k concatenations in a loop", function()
    local s = ""
    for i = 1, 20000 do s = s .. "x" end
    return #s
end)

time("table.concat of 100k pieces", function()
    local parts = {}
    for i = 1, 100000 do parts[i] = tostring(i) end
    return #table.concat(parts, ",")
end)

time("sort 100k random numbers", function()
    math.randomseed(1)
    local t = {}
    for i = 1, 100000 do t[i] = math.random(1, 1000000) end
    table.sort(t)
    return t[1] <= t[2]
end)

time("string.gsub and patterns, 10k", function()
    local n = 0
    for i = 1, 10000 do
        local s = string.format("item %d: value=%d;", i, i * 3)
        local k, v = s:match("(%w+) %d+: value=(%d+)")
        n = n + #k + tonumber(v)
    end
    return n
end)

time("method calls on objects, 1e6", function()
    local P = {}
    P.__index = P
    function P.new(x) return setmetatable({ x = x }, P) end
    function P:inc() self.x = self.x + 1 end
    local p = P.new(0)
    for _ = 1, 1000000 do p:inc() end
    return p.x
end)

time("closures and upvalues, 1e6", function()
    local function counter()
        local c = 0
        return function() c = c + 1; return c end
    end
    local f = counter()
    for _ = 1, 999999 do f() end
    return f()
end)

time("coroutine switches, 100k", function()
    local co = coroutine.wrap(function()
        for i = 1, 100000 do coroutine.yield(i) end
        return 0
    end)
    local s = 0
    for _ = 1, 100000 do s = s + co() end
    return s
end)
