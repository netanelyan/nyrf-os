-- whole small programs

-- a sieve
local function sieve(n)
    local is = {}
    for i = 2, n do is[i] = true end
    for i = 2, math.floor(math.sqrt(n)) do
        if is[i] then for j = i * i, n, i do is[j] = false end end
    end
    local out = {}
    for i = 2, n do if is[i] then out[#out + 1] = i end end
    return out
end
local primes = sieve(10000)
print(#primes, primes[1], primes[100], primes[#primes])

-- eight queens
local function queens(n)
    local count, cols, d1, d2 = 0, {}, {}, {}
    local function place(r)
        if r > n then count = count + 1; return end
        for c = 1, n do
            if not cols[c] and not d1[r + c] and not d2[r - c + n] then
                cols[c], d1[r + c], d2[r - c + n] = true, true, true
                place(r + 1)
                cols[c], d1[r + c], d2[r - c + n] = nil, nil, nil
            end
        end
    end
    place(1)
    return count
end
print("queens", queens(6), queens(8))

-- JSON encode and decode
local json = {}
local function esc(s)
    return (s:gsub('[%c"\\]', function(c)
        local m = { ['"'] = '\\"', ["\\"] = "\\\\", ["\n"] = "\\n", ["\t"] = "\\t", ["\r"] = "\\r" }
        return m[c] or string.format("\\u%04x", c:byte())
    end))
end
function json.encode(v)
    local t = type(v)
    if t == "nil" then return "null"
    elseif t == "boolean" then return tostring(v)
    elseif t == "number" then
        if math.type(v) == "integer" then return tostring(v) end
        return string.format("%.14g", v)
    elseif t == "string" then return '"' .. esc(v) .. '"'
    elseif t == "table" then
        if #v > 0 or next(v) == nil then
            local parts = {}
            for i = 1, #v do parts[i] = json.encode(v[i]) end
            return "[" .. table.concat(parts, ",") .. "]"
        end
        local keys = {}
        for k in pairs(v) do keys[#keys + 1] = k end
        table.sort(keys)
        local parts = {}
        for _, k in ipairs(keys) do parts[#parts + 1] = json.encode(tostring(k)) .. ":" .. json.encode(v[k]) end
        return "{" .. table.concat(parts, ",") .. "}"
    end
    error("cannot encode " .. t)
end
function json.decode(s)
    local pos = 1
    local function ws() pos = s:find("%S", pos) or #s + 1 end
    local value
    local function str()
        local out = {}
        pos = pos + 1
        while true do
            local c = s:sub(pos, pos)
            if c == '"' then pos = pos + 1; break end
            if c == "\\" then
                local n = s:sub(pos + 1, pos + 1)
                local map = { n = "\n", t = "\t", r = "\r", ['"'] = '"', ["\\"] = "\\", ["/"] = "/" }
                if n == "u" then
                    out[#out + 1] = utf8.char(tonumber(s:sub(pos + 2, pos + 5), 16))
                    pos = pos + 6
                else
                    out[#out + 1] = map[n]
                    pos = pos + 2
                end
            else
                out[#out + 1] = c
                pos = pos + 1
            end
        end
        return table.concat(out)
    end
    function value()
        ws()
        local c = s:sub(pos, pos)
        if c == "{" then
            local obj = {}
            pos = pos + 1
            ws()
            if s:sub(pos, pos) == "}" then pos = pos + 1; return obj end
            while true do
                ws()
                local k = str()
                ws()
                pos = pos + 1 -- :
                obj[k] = value()
                ws()
                local d = s:sub(pos, pos)
                pos = pos + 1
                if d == "}" then return obj end
            end
        elseif c == "[" then
            local arr = {}
            pos = pos + 1
            ws()
            if s:sub(pos, pos) == "]" then pos = pos + 1; return arr end
            while true do
                arr[#arr + 1] = value()
                ws()
                local d = s:sub(pos, pos)
                pos = pos + 1
                if d == "]" then return arr end
            end
        elseif c == '"' then return str()
        elseif s:sub(pos, pos + 3) == "true" then pos = pos + 4; return true
        elseif s:sub(pos, pos + 4) == "false" then pos = pos + 5; return false
        elseif s:sub(pos, pos + 3) == "null" then pos = pos + 4; return nil
        else
            local num = s:match("^-?%d+%.?%d*[eE]?[-+]?%d*", pos)
            pos = pos + #num
            return math.tointeger(tonumber(num)) or tonumber(num)
        end
    end
    return value()
end
local data = { name = "nyrf", version = 5.4, tags = { "os", "lua", "json" }, nested = { a = 1, b = { true, false } }, text = "line\n\"quoted\"" }
local enc = json.encode(data)
print(enc)
local dec = json.decode(enc)
print(dec.name, dec.version, #dec.tags, dec.tags[3], dec.nested.b[1], dec.nested.b[2], dec.text == data.text)
print(json.encode(json.decode('{"x": [1, 2.5, -3e2, "\\u0041"], "y": {}}')))

-- binary trees, to make garbage
local function make(d)
    if d == 0 then return { false, false } end
    return { make(d - 1), make(d - 1) }
end
local function check(t)
    if not t[1] then return 1 end
    return 1 + check(t[1]) + check(t[2])
end
local total = 0
for _ = 1, 20 do total = total + check(make(10)) end
print("tree nodes", total)

-- a class with inheritance and tostring
local Shape = {}
Shape.__index = Shape
function Shape.new(name) return setmetatable({ name = name }, Shape) end
function Shape:area() return 0 end
function Shape:__tostring() return self.name .. " with area " .. string.format("%.2f", self:area()) end
local Circle = setmetatable({}, { __index = Shape })
Circle.__index = Circle
Circle.__tostring = Shape.__tostring
function Circle.new(r) local c = Shape.new("circle"); c.r = r; return setmetatable(c, Circle) end
function Circle:area() return math.pi * self.r ^ 2 end
local Rect = setmetatable({}, { __index = Shape })
Rect.__index = Rect
Rect.__tostring = Shape.__tostring
function Rect.new(w, h) local r = Shape.new("rect"); r.w, r.h = w, h; return setmetatable(r, Rect) end
function Rect:area() return self.w * self.h end
local shapes = { Circle.new(1), Rect.new(2, 3), Circle.new(0.5), Shape.new("point") }
table.sort(shapes, function(a, b) return a:area() < b:area() end)
for _, s in ipairs(shapes) do print(tostring(s)) end

-- gcd, factors, collatz
local function gcd(a, b) while b ~= 0 do a, b = b, a % b end return a end
print(gcd(48, 18), gcd(17, 5), gcd(0, 9))
local function factors(n)
    local f = {}
    local d = 2
    while n > 1 do
        while n % d == 0 do f[#f + 1] = d; n = n // d end
        d = d + 1
    end
    return table.concat(f, "*")
end
print(factors(360), factors(97), factors(1001), factors(2^20))
local function collatz(n) local steps = 0; while n ~= 1 do n = n % 2 == 0 and n // 2 or 3 * n + 1; steps = steps + 1 end return steps end
local best, bestn = 0, 0
for i = 1, 3000 do local c = collatz(i); if c > best then best, bestn = c, i end end
print("collatz", bestn, best)

-- string building and splitting
local function split(s, sep)
    local out = {}
    for piece in (s .. sep):gmatch("(.-)" .. sep:gsub("%p", "%%%0")) do out[#out + 1] = piece end
    return out
end
local sp = split("a,b,,c", ",")
print(#sp, table.concat(sp, "|"))
local csv = "name,age\nann,30\nbob,25\n"
local rows = {}
for line in csv:gmatch("[^\n]+") do rows[#rows + 1] = split(line, ",") end
print(#rows, rows[2][1], rows[3][2])
local buf = {}
for i = 1, 1000 do buf[#buf + 1] = string.format("%04d", i) end
local joined = table.concat(buf)
print(#joined, joined:sub(1, 12), joined:sub(-8))

-- matrix multiply
local function matmul(a, b)
    local n, m, p = #a, #b, #b[1]
    local c = {}
    for i = 1, n do
        c[i] = {}
        for j = 1, p do
            local s = 0
            for k = 1, m do s = s + a[i][k] * b[k][j] end
            c[i][j] = s
        end
    end
    return c
end
local m = matmul({ { 1, 2 }, { 3, 4 } }, { { 5, 6 }, { 7, 8 } })
print(m[1][1], m[1][2], m[2][1], m[2][2])

-- a queue and a stack
local Queue = {}
Queue.__index = Queue
function Queue.new() return setmetatable({ first = 1, last = 0, items = {} }, Queue) end
function Queue:push(v) self.last = self.last + 1; self.items[self.last] = v end
function Queue:pop() local v = self.items[self.first]; self.items[self.first] = nil; self.first = self.first + 1; return v end
function Queue:empty() return self.first > self.last end
local q = Queue.new()
for i = 1, 5 do q:push(i * i) end
local popped = {}
while not q:empty() do popped[#popped + 1] = q:pop() end
print(table.concat(popped, " "))

-- breadth-first search on a grid
local grid = { "S.#.....", ".##.###.", "....#...", ".##...#E" }
local H, W = #grid, #grid[1]
local sr, sc, er, ec
for r = 1, H do for c = 1, W do
    local ch = grid[r]:sub(c, c)
    if ch == "S" then sr, sc = r, c elseif ch == "E" then er, ec = r, c end
end end
local dist = { [sr * 100 + sc] = 0 }
local bq = Queue.new()
bq:push({ sr, sc })
while not bq:empty() do
    local cur = bq:pop()
    local r, c = cur[1], cur[2]
    for _, d in ipairs({ { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } }) do
        local nr, nc = r + d[1], c + d[2]
        if nr >= 1 and nr <= H and nc >= 1 and nc <= W and grid[nr]:sub(nc, nc) ~= "#" and not dist[nr * 100 + nc] then
            dist[nr * 100 + nc] = dist[r * 100 + c] + 1
            bq:push({ nr, nc })
        end
    end
end
print("path length", dist[er * 100 + ec])
