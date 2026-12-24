-- tables and the table library

local function keys(t)
    local ks = {}
    for k in pairs(t) do ks[#ks + 1] = tostring(k) end
    table.sort(ks)
    return table.concat(ks, ",")
end

local t = { 10, 20, 30, x = 1, y = 2, [100] = "h", ["a b"] = 3 }
print(#t, t[1], t.x, t["a b"], t[100], t[4])
print(keys(t))
t[4] = 40
print(#t, t[4])
t[#t + 1] = 50
print(#t, t[5])
t.x = nil
print(keys(t))
local e = {}
print(#e, next(e))
local n = { [1] = "a", [2] = "b", [3] = "c" }
print(#n, n[2])
local f = { [1.0] = "one", [2] = "two" }
print(f[1], f[2.0], math.type(next(f)))
local nested = { a = { b = { c = "deep" } } }
print(nested.a.b.c, nested["a"]["b"]["c"])
local tk = {}
local k1, k2 = {}, {}
tk[k1] = "first"
tk[k2] = "second"
print(tk[k1], tk[k2], tk[{}])
tk[true] = "yes"
tk[1.5] = "float"
print(tk[true], tk[1.5])

-- ipairs stops at the first nil
local holes = { 1, 2, nil, 4 }
local cnt = 0
for _ in ipairs(holes) do cnt = cnt + 1 end
print("ipairs", cnt)

-- pairs over a large table, and deletion while iterating
local big = {}
for i = 1, 1000 do big["k" .. i] = i end
local sum = 0
for k, v in pairs(big) do sum = sum + v; big[k] = nil end
print("sum", sum, next(big))

-- insert, remove
local l = { 1, 2, 3 }
table.insert(l, 4)
table.insert(l, 1, 0)
table.insert(l, 3, 1.5)
print(table.concat(l, " "))
print(table.remove(l), table.remove(l, 1), table.concat(l, " "))
print(table.remove({}), #l)
local r = { "a" }
print(table.remove(r, 1), #r, table.remove(r))

-- concat
print(table.concat({ 1, 2, 3 }), table.concat({ 1, 2, 3 }, ", "), table.concat({ "a", "b", "c" }, "-", 2, 3))
print(table.concat({}, "x"), table.concat({ 1.5, 2, "z" }, "|"))

-- sort
local s = { 5, 2, 8, 1, 9, 3 }
table.sort(s)
print(table.concat(s, " "))
table.sort(s, function(a, b) return a > b end)
print(table.concat(s, " "))
local words = { "banana", "apple", "Cherry", "date" }
table.sort(words)
print(table.concat(words, " "))
table.sort(words, function(a, b) return a:lower() < b:lower() end)
print(table.concat(words, " "))
local recs = { { n = "x", v = 3 }, { n = "y", v = 1 }, { n = "z", v = 2 } }
table.sort(recs, function(a, b) return a.v < b.v end)
print(recs[1].n, recs[2].n, recs[3].n)
local many = {}
for i = 1, 500 do many[i] = (i * 7919) % 1000 end
table.sort(many)
local sorted = true
for i = 2, #many do if many[i - 1] > many[i] then sorted = false end end
print("500 sorted", sorted, many[1], many[500])

-- pack, unpack, move
local p = table.pack(1, nil, 3)
print(p.n, p[1], p[2], p[3])
print(table.unpack({ 1, 2, 3 }, -1, 1))
local m = table.move({ 1, 2, 3 }, 1, 3, 2)
print(table.concat(m, ","))
local m2 = table.move({ 1, 2, 3 }, 1, 3, 1, {})
print(table.concat(m2, ","))
print(table.concat(table.move({ 1, 2, 3, 4, 5 }, 2, 4, 1), ","))

-- length of a sequence built in different ways
local seq = {}
for i = 10, 1, -1 do seq[i] = i end
print(#seq)
local seq2 = {}
for i = 1, 100 do seq2[i] = i end
for i = 100, 51, -1 do seq2[i] = nil end
print(#seq2)

-- tables as sets and counters
local words2 = { "a", "b", "a", "c", "b", "a" }
local counts = {}
for _, w in ipairs(words2) do counts[w] = (counts[w] or 0) + 1 end
print(counts.a, counts.b, counts.c)

-- rawequal, rawlen, rawget, rawset
print(rawlen({ 1, 2 }), rawlen("abc"), rawequal(t, t), rawequal({}, {}))
local rt = {}
rawset(rt, "k", "v")
print(rawget(rt, "k"), rawget(rt, "missing"))

-- next by hand
local nt = { a = 1 }
local k, v = next(nt)
print(k, v, next(nt, k))

-- a matrix
local mat = {}
for i = 1, 3 do
    mat[i] = {}
    for j = 1, 3 do mat[i][j] = i * j end
end
for i = 1, 3 do print(table.concat(mat[i], " ")) end

-- table with 100k elements
local hundred = {}
for i = 1, 100000 do hundred[i] = i end
print(#hundred, hundred[50000])
local hs = 0
for i = 1, #hundred do hs = hs + hundred[i] end
print(hs)
