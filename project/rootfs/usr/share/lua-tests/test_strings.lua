-- strings: the basic functions, escapes, utf8

local s = "Hello, World"
print(#s, s:len(), s:upper(), s:lower(), s:reverse())
print(s:sub(1, 5), s:sub(-5), s:sub(-5, -2), s:sub(8), s:sub(0), s:sub(100), s:sub(5, 2), s:sub(-100, 3))
print(s:byte(1), s:byte(-1), s:byte(1, 3))
print(string.char(76, 117, 97), string.char())
print(("ab"):rep(3), ("ab"):rep(3, ","), ("x"):rep(0), ("x"):rep(-1), (""):rep(5))
print(("%d"):format(42), s:find("World"), s:find("o"), s:find("o", 6), s:find("xyz"))
print(s:find("o", -3), s:find("", 1), s:find("", 13), s:find("", 14), s:find("l", 1, true))
print(("a.b.c"):find(".", 1, true), ("a.b.c"):find("%."), ("a+b"):find("+", 1, true))
print("tab:\t|", "nl escaped", "quote:\"", 'single:\'', "back\\slash")
print("\65\066\x43\u{44}", "\z
       continued", #"\0", ("\0abc"):byte(1, 2))
print([[long
string]], [==[with ]] inside]==], #[[
starts after newline]])
print("\u{7FF}", "\u{FFFF}" == "\xEF\xBF\xBF", #"\u{10FFFF}", #"\u{7FFFFFFF}")
print(("x"):upper(), ("ÄÖ"):upper(), ("MiXeD"):lower())
print(string.len("\n\n"), ("abc"):byte(10), select("#", ("abc"):byte(10)))
print(tostring(12):rep(2), (12):type(), ("5") + 0)
print(("  trim me  "):match("^%s*(.-)%s*$") .. "|")
local parts = {}
for w in ("a,b,,c"):gmatch("([^,]*)") do parts[#parts + 1] = "[" .. w .. "]" end
print(table.concat(parts))
print(("hello"):rep(2, " "), ("abc"):sub(2, 2), ("abc"):byte(-1))

-- comparison and concatenation
print("a" .. "b" .. 1 .. 2.5, "x" == "x", "x" ~= "y", "abc" < "abd", "B" < "a")
local acc = {}
for i = 1, 10 do acc[#acc + 1] = i end
print(table.concat(acc, "+"))
local str = ""
for i = 1, 100 do str = str .. (i % 10) end
print(#str, str:sub(1, 20))

-- utf8
print(utf8.char(72, 228, 8364, 128512), utf8.charpattern)
print(utf8.len("häll€"), utf8.len("abc"), utf8.len(""), utf8.len("\xff"))
print(utf8.codepoint("häll€", 1, -1))
for p, c in utf8.codes("aé€") do io.write(p, ":", c, " ") end
print()
print(utf8.offset("aé€x", 3), utf8.offset("aé€x", -1), utf8.offset("abc", 5), utf8.offset("aé€", 0, 3))
local count = 0
for ch in ("añb€"):gmatch(utf8.charpattern) do count = count + 1 end
print("chars", count)

-- string library through the metatable
local mt = getmetatable("")
print(type(mt), mt.__index == string, ("x").len == string.len)
print(#string.format("%s", string.rep("a", 1000)))

-- tostring and tonumber round trips
for _, v in ipairs({ 0.1, 1/3, 1e100, -2.5, 123456789, 2^53 }) do
    io.write(tostring(tonumber(tostring(v)) == v), " ")
end
print()
print(string.format("%q", "line1\nline2\t\0end\"q\\"))
print(string.format("%q", 1/3) == string.format("%q", 1/3), string.format("%q", 255), string.format("%q", math.mininteger))
print(load("return " .. string.format("%q", "a\nb\0c\200"))() == "a\nb\0c\200")
