-- the math library

local function p6(...)
    local t = table.pack(...)
    for i = 1, t.n do
        local v = t[i]
        t[i] = math.type(v) == "float" and string.format("%.6f", v) or tostring(v)
    end
    print(table.concat(t, " "))
end

p6(math.floor(3.7), math.floor(-3.7), math.ceil(3.2), math.ceil(-3.2), math.floor(5), math.ceil(-0.5))
print(math.type(math.floor(3.7)), math.type(math.floor(2^70)), math.floor(-0.0))
p6(math.abs(-5), math.abs(5.5), math.abs(math.mininteger), math.abs(-0.0))
p6(math.max(3, 7, 1), math.max(1.5, 2), math.min(3, 7, 1), math.min(-1, -1.5), math.max(5))
print(math.type(math.max(1, 2.0)), math.type(math.max(2.0, 1)))
p6(math.fmod(7, 3), math.fmod(-7, 3), math.fmod(7, -3), math.fmod(7.5, 2), math.fmod(-7.5, 2))
print(pcall(math.fmod, 1, 0))
print(math.fmod(1, 0.0) ~= math.fmod(1, 0.0))
p6(math.modf(3.7), math.modf(-3.7), math.modf(5), math.modf(math.huge))
p6(math.sqrt(16), math.sqrt(2), math.exp(0), math.exp(1), math.log(1), math.log(math.exp(2)))
p6(math.log(8, 2), math.log(100, 10), math.log(27, 3), math.log(1024, 2))
p6(math.sin(0), math.sin(math.pi / 2), math.cos(0), math.cos(math.pi), math.tan(math.pi / 4))
p6(math.asin(1), math.acos(1), math.atan(1), math.atan(1, -1), math.atan(-1, -1), math.atan(0, -1))
p6(math.pi, math.huge, -math.huge)
print(math.maxinteger, math.mininteger, math.maxinteger + 1 == math.mininteger)
print(math.tointeger(5.0), math.tointeger(5.5), math.tointeger("x"), math.tointeger(2^63))
print(math.type(1), math.type(1.0), math.type("1"), math.ult(1, -1), math.ult(-1, 1))
print(7 // 2, 7.0 // 2, -7 // 2, 7 % 2.5, 2^2, 10 / 4)

-- random: in range, and repeatable after a seed
math.randomseed(42)
local seq1 = {}
for i = 1, 5 do seq1[i] = math.random(100) end
math.randomseed(42)
local same = true
for i = 1, 5 do if math.random(100) ~= seq1[i] then same = false end end
print("repeatable", same)
local inrange = true
for _ = 1, 1000 do
    local r = math.random(5, 10)
    if r < 5 or r > 10 or math.type(r) ~= "integer" then inrange = false end
    local f = math.random()
    if f < 0 or f >= 1 then inrange = false end
end
print("in range", inrange)
print(math.random(7, 7), pcall(math.random, 3, 1))
print(math.type(math.random(0)))

-- numeric edge cases
print(0/0 ~= 0/0, math.huge > math.maxinteger, -math.huge < math.mininteger)
print(1/0, -1/0, math.huge - math.huge ~= math.huge - math.huge)
print(2^1023 * 2, 2^-1074 / 2, 5 // 0.0, -5 // 0.0, 0/0 == 0/0)
print(string.format("%.6f", 1e-300 * 1e-300), 1e308 + 1e308)
print(3 % -2, -3 % 2, 3.0 % -2, -3.0 % 2, 5.5 % -1.5)
print(math.floor(-5 / 2), -5 // 2, math.ceil(-5 / 2))
print(8 >> 1, 8 << 1, -8 >> 1, 1 << -1, 2 >> -1, ~0 >> 60)
print(5 & 3.0, pcall(function() return 5 & 3.5 end))

-- integer and float arithmetic agree where they should
local ok = true
for i = -100, 100 do
    for j = -10, 10 do
        if j ~= 0 then
            if i // j ~= math.floor(i / j) then ok = false end
            if i % j ~= i - (i // j) * j then ok = false end
        end
    end
end
print("division laws", ok)

-- conversions between integer and float
print(2^53 + 1 == 2^53, math.tointeger(2^53), 9007199254740993 == 2^53)
print(math.maxinteger // 1 == math.maxinteger, math.maxinteger + 1.0 == 2^63)
print(string.format("%.0f", 2^62), string.format("%d", 2^62))
