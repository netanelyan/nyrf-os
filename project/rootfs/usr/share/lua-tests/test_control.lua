-- statements: if, loops, goto, varargs, multiple results

local function classify(n)
    if n < 0 then return "negative"
    elseif n == 0 then return "zero"
    elseif n < 10 then return "small"
    else return "large" end
end
print(classify(-5), classify(0), classify(5), classify(50))

local s = 0
for i = 1, 10 do s = s + i end
print("sum 1..10", s)
for i = 10, 1, -3 do io.write(i, " ") end
print()
for i = 1, 2, 0.5 do io.write(i, " ") end
print()
for i = 1.0, 3 do io.write(i, " ") end
print()
for i = 5, 1 do print("never") end
for i = math.maxinteger - 2, math.maxinteger do io.write(i, " ") end
print()
for i = math.mininteger, math.mininteger + 2 do io.write(i, " ") end
print()
for i = 1, 3 do
    local j = i * 2
    i = j -- the copy, not the loop
    io.write(i, " ")
end
print()
for i = 1, 3.5 do io.write(i, " ") end
print()
for i = -1, -3.5, -1 do io.write(i, " ") end
print()

local n = 0
while n < 5 do n = n + 1 end
print("while", n)
repeat n = n - 1 until n <= 2
print("repeat", n)
repeat local k = n; n = n + 1 until k >= 4
print("repeat sees its local", n)

for i = 1, 10 do
    if i > 3 then break end
    io.write(i, ",")
end
print()
local count = 0
while true do
    count = count + 1
    if count == 7 then break end
end
print("broke at", count)

-- goto: continue, loops, nested
for i = 1, 5 do
    if i % 2 == 0 then goto continue end
    io.write(i, " ")
    ::continue::
end
print()
local k = 1
::top::
if k <= 3 then
    io.write("k", k, " ")
    k = k + 1
    goto top
end
print()
do
    local i = 1
    ::a:: if i > 3 then goto done end
    io.write("[", i, "]")
    i = i + 1
    goto a
    ::done::
end
print()
for i = 1, 3 do
    for j = 1, 3 do
        if j == 2 then goto next_i end
        io.write(i, j, " ")
    end
    ::next_i::
end
print()

-- varargs and multiple results
local function va(...) return select("#", ...), ... end
print(va())
print(va(nil))
print(va(1, nil, 3))
print(va(nil, nil))
local function first(...) local a = ... return a end
print(first(9, 8, 7))
local function pack2(...) return { ... } end
print(#pack2(1, 2, 3), #pack2())
local function mr() return 1, 2, 3 end
print(mr())
print(mr(), 10)
print((mr()))
local t = { mr(), mr() }
print(#t, t[1], t[4])
local x, y, z, w = mr()
print(x, y, z, w)
x, y = mr(), 20
print(x, y)
print(select(-1, 1, 2, 3), select(2, mr()))
print(table.unpack({ 1, 2, 3 }))
print(table.unpack({ 1, 2, 3 }, 2))
print(table.unpack({ 1, 2, 3 }, 2, 3), table.unpack({}, 1, 2))
local function sum(...)
    local s = 0
    for _, v in ipairs({ ... }) do s = s + v end
    return s
end
print(sum(1, 2, 3, 4, 5), sum())
local function count_args(...) return select("#", ...) end
print(count_args(table.unpack({ 1, 2, nil, 4 }, 1, 4)))
print(string.format("%s %s", mr()))

-- numeric for with large ranges and float accumulations
local acc = 0
for i = 0, 1, 0.1 do acc = acc + 1 end
print("float steps", acc)
local cnt = 0
for _ = 1, 100000 do cnt = cnt + 1 end
print("100000 iterations", cnt)

-- nested functions and recursion
local function fact(n) if n <= 1 then return 1 end return n * fact(n - 1) end
print(fact(10), fact(20), fact(21))
local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end
print(fib(20))
local function tail(n, acc) if n == 0 then return acc end return tail(n - 1, acc + 1) end
print("tail calls", tail(200000, 0))
local function even(n) if n == 0 then return true end return odd(n - 1) end
function odd(n) if n == 0 then return false end return even(n - 1) end
print(even(10001), odd(10001))
local depth = 0
local function deep(n) depth = n; if n < 10000 then return 1 + deep(n + 1) end return 0 end
print("deep recursion", deep(1), depth)
