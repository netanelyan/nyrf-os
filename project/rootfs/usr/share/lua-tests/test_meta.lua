-- metatables and metamethods

local V = {}
V.__index = V
function V.new(x, y) return setmetatable({ x = x, y = y }, V) end
V.__add = function(a, b) return V.new(a.x + b.x, a.y + b.y) end
V.__sub = function(a, b) return V.new(a.x - b.x, a.y - b.y) end
V.__mul = function(a, b)
    if type(a) == "number" then return V.new(a * b.x, a * b.y) end
    if type(b) == "number" then return V.new(a.x * b, a.y * b) end
    return a.x * b.x + a.y * b.y
end
V.__div = function(a, b) return V.new(a.x / b, a.y / b) end
V.__mod = function(a, b) return V.new(a.x % b, a.y % b) end
V.__pow = function(a, b) return V.new(a.x ^ b, a.y ^ b) end
V.__unm = function(a) return V.new(-a.x, -a.y) end
V.__idiv = function(a, b) return V.new(a.x // b, a.y // b) end
V.__eq = function(a, b) return a.x == b.x and a.y == b.y end
V.__lt = function(a, b) return a:len2() < b:len2() end
V.__le = function(a, b) return a:len2() <= b:len2() end
V.__len = function(a) return 2 end
V.__concat = function(a, b)
    local function s(v) return type(v) == "table" and tostring(v) or v end
    return s(a) .. s(b)
end
V.__tostring = function(v) return "(" .. v.x .. "," .. v.y .. ")" end
V.__call = function(self, k) return self[k] end
function V:len2() return self.x * self.x + self.y * self.y end

local a, b = V.new(1, 2), V.new(3, 4)
print(tostring(a + b), tostring(b - a), a * b, tostring(a * 2), tostring(3 * a))
print(tostring(b / 2), tostring(b % 2), tostring(a ^ 2), tostring(-a), tostring(b // 2))
print(a == V.new(1, 2), a ~= b, a < b, a <= b, b > a, b >= a, #a)
print(a .. "!", "v=" .. a, a .. b)
print(a("x"), a("y"), a.len2(b))

-- bitwise metamethods
local B = setmetatable({}, {
    __band = function() return "band" end, __bor = function() return "bor" end,
    __bxor = function() return "bxor" end, __shl = function() return "shl" end,
    __shr = function() return "shr" end, __bnot = function() return "bnot" end,
})
print(B & 1, 1 | B, B ~ B, B << 1, B >> 1, ~B)

-- __index as a table and as a function, chains
local base = { greet = function() return "hello from base" end, kind = "base" }
local derived = setmetatable({ kind = "derived" }, { __index = base })
local leaf = setmetatable({}, { __index = derived })
print(leaf.greet(), leaf.kind, rawget(leaf, "kind"))
local dyn = setmetatable({}, { __index = function(t, k) return k .. "?" end })
print(dyn.anything, dyn[1], rawget(dyn, "anything"))
local default = setmetatable({}, { __index = function() return 0 end })
default.x = default.x + 5
print(default.x, default.y)

-- __newindex
local log = {}
local guarded = setmetatable({}, { __newindex = function(t, k, v) log[#log + 1] = k; rawset(t, k, v * 10) end })
guarded.a = 1
guarded.a = 2
guarded.b = 3
print(guarded.a, guarded.b, table.concat(log, ","))
local store = {}
local proxy = setmetatable({}, { __newindex = store, __index = store })
proxy.z = 26
print(rawget(proxy, "z"), store.z, proxy.z)
local ro = setmetatable({}, { __newindex = function() error("read-only table", 2) end })
print(pcall(function() ro.x = 1 end))

-- classes with inheritance
local Animal = {}
Animal.__index = Animal
function Animal.new(name, sound)
    local self = setmetatable({}, Animal)
    self.name, self.sound = name, sound
    return self
end
function Animal:speak() return self.name .. " says " .. self.sound end
function Animal:kind() return "animal" end
local Dog = setmetatable({}, { __index = Animal })
Dog.__index = Dog
function Dog.new(name)
    local self = Animal.new(name, "woof")
    return setmetatable(self, Dog)
end
function Dog:kind() return "dog" end
function Dog:fetch() return self.name .. " fetches" end
local d = Dog.new("Rex")
local c = Animal.new("Tom", "meow")
print(d:speak(), d:kind(), d:fetch(), c:speak(), c:kind())
print(getmetatable(d) == Dog, getmetatable(c) == Animal, c.fetch)

-- __metatable protects
local locked = setmetatable({}, { __metatable = "locked" })
print(getmetatable(locked), pcall(setmetatable, locked, {}))
print(getmetatable("abc").__index == string)

-- __name and tostring
local Named = setmetatable({}, { __name = "MyType" })
print((tostring(Named):gsub("0x%x+", "ADDR")))

-- __eq only for tables both with it; different types never equal
local e1 = setmetatable({}, { __eq = function() return true end })
local e2 = setmetatable({}, { __eq = function() return true end })
print(e1 == e2, e1 == {}, e1 == 1, rawequal(e1, e2))

-- __lt for sorting objects
local items = {}
for _, v in ipairs({ 5, 3, 9, 1 }) do items[#items + 1] = V.new(v, 0) end
table.sort(items)
local xs = {}
for _, v in ipairs(items) do xs[#xs + 1] = v.x end
print(table.concat(xs, " "))

-- __pairs
local pt = setmetatable({}, { __pairs = function(t)
    local i = 0
    return function() i = i + 1; if i <= 3 then return i, i * i end end, t, nil
end })
for k, v in pairs(pt) do io.write(k, "=", v, " ") end
print()

-- weak tables let go of what nothing else holds
local wv = setmetatable({}, { __mode = "v" })
for i = 1, 100 do wv[i] = { i } end
local strong = wv[50]
local wk = setmetatable({}, { __mode = "k" })
local key = {}
wk[key] = "kept"
for i = 1, 100 do wk[{ i }] = i end
wk.name = "strings stay"
for _ = 1, 3 do local junk = {}; for i = 1, 1000 do junk[i] = { i } end end
collectgarbage()
collectgarbage()
local nk = 0
for _ in pairs(wk) do nk = nk + 1 end
print("weak", wv[1] == nil, wv[50] == strong, wk[key], wk.name, nk < 10)

-- __index on strings through the string table
string.shout = function(s) return s:upper() .. "!" end
print(("hey"):shout())
string.shout = nil

-- rawget/rawset bypass
local mt = { __index = function() return "meta" end, __newindex = function() error("no") end }
local rt = setmetatable({}, mt)
rawset(rt, "k", "raw")
print(rt.k, rawget(rt, "other"), rt.other)

-- __len and __index together for a proxy array
local arr = setmetatable({}, { __len = function() return 3 end, __index = function(_, i) return i * 100 end })
print(#arr, arr[2])
local parts = {}
for i, v in ipairs(arr) do if i > 3 then break end parts[#parts + 1] = v end
print(table.concat(parts, ","))
print(table.unpack(arr))
print(table.concat(arr, ","))
