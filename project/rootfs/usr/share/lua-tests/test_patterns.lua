-- Lua patterns: find, match, gmatch, gsub

local function show(...)
    local t = table.pack(...)
    for i = 1, t.n do t[i] = tostring(t[i]) end
    print(table.concat(t, " "))
end

show(("hello world"):match("^(%w+)"))
show(("key = value"):match("(%w+)%s*=%s*(%w+)"))
show(("2024-12-24"):match("(%d+)-(%d+)-(%d+)"))
show(("  spaces  "):match("^%s*(.-)%s*$"))
show(("abc123def"):match("%a+"), ("abc123def"):match("%d+"), ("abc123def"):match("%a+", 4))
show(("[tag]"):match("%[(.-)%]"), ("f(a(b)c)d"):match("%b()"), ("{x{y}z}"):match("%b{}"))
show(("THE (quick) fox"):find("%f[%a]%a+"), ("hello"):find("l+"))
show(("aaa"):match("a-"), ("aaa"):match("a-$"), ("aaa"):match("a*"), ("aaa"):match("a+"), ("aaa"):match("a?"))
show(("x = 10, y = 20"):match("y = (%d+)"), ("no digits"):match("%d+"))
show(("hello"):match("()ll()"), ("hello"):find("()l"))
show(("abcabc"):match("(a)(b)(c)%1%2%3"), ("abab"):match("(ab)%1"))
show(("a.b"):match("%."), ("a+b"):match("%+"), ("100%"):match("%d+%%"))
show(("CamelCaseWord"):match("%u%l+"), ("x1y2z3"):match("[%a%d]+"), ("--x--"):match("[^-]+"))
show(("0x1F"):match("^0[xX](%x+)$"), ("tab\there"):match("%c"), ("a,b;c"):match("[%p]"))
show(("café"):match("[\128-\255]+"), (""):match(".*"), (""):match(".+"))
show(("one two  three"):find("%s+"), ("end"):match("d$"), ("end$"):match("d%$"))
show(("[]"):match("[]]"), ("a-b"):match("[a-]+"), ("^x"):match("[%^x]+"), ("abc"):match("[^%a]"))
show(string.find("abc", "b", -1), string.find("abc", "b", -2), string.find("abc", "^b"), string.find("abc", "^a"))

-- gmatch
local words = {}
for w in ("the quick brown fox"):gmatch("%a+") do words[#words + 1] = w end
show(#words, table.concat(words, "|"))
local kv = {}
for k, v in ("a=1, b=2, c=3"):gmatch("(%w+)=(%w+)") do kv[#kv + 1] = k .. ":" .. v end
show(table.concat(kv, " "))
local nums = {}
for n in ("1,22,,333"):gmatch("%d*") do nums[#nums + 1] = "<" .. n .. ">" end
show(table.concat(nums))
local pos = {}
for p in ("banana"):gmatch("()a") do pos[#pos + 1] = p end
show(table.concat(pos, ","))
local from = {}
for w in ("one two three"):gmatch("%a+", 5) do from[#from + 1] = w end
show(table.concat(from, ","))

-- gsub
show(("hello world"):gsub("o", "0"))
show(("hello world"):gsub("o", "0", 1))
show(("hello"):gsub("", "-"))
show(("abc"):gsub(".", "%0%0"))
show(("hello world"):gsub("(%w+)", "<%1>"))
show(("hello world"):gsub("(%w+) (%w+)", "%2 %1"))
show(("$name is $age"):gsub("%$(%w+)", { name = "Ann", age = 30 }))
show(("$name is $unknown"):gsub("%$(%w+)", { name = "Ann" }))
show(("1 2 3"):gsub("%d", function(d) return d * 2 end))
show(("a b c"):gsub("%a", function(c) if c == "b" then return nil end return c:upper() end))
show(("x"):gsub("x", "%%"))
show(("abc"):gsub("b*", "-"))
show(("  a  b  "):gsub("^%s+", ""))
show(("hello"):gsub("l+", function(m) return "[" .. #m .. "]" end))
show(string.gsub("abc", "(b)", "%1%1", 5))
show(("path/to/file.txt"):gsub("/", "\\"))
show(("CSV,line,here"):gsub(",", ";"))
show(("x=1 y=2"):gsub("(%w)=(%d)", "%2=%1"))
show(("aaa"):gsub("a", "b", 0))
show(("tab\tsep"):gsub("\t", "    "))
show(pcall(string.gsub, "x", "(", ""))
show(pcall(string.match, "x", "[a"))
show(pcall(string.gsub, "x", "x", "%2"))
show(pcall(string.find, "x", "%"))
show(pcall(string.rep))

-- a word frequency count with patterns
local text = [[the cat sat on the mat the end]]
local freq = {}
for w in text:gmatch("%a+") do freq[w] = (freq[w] or 0) + 1 end
local ks = {}
for k in pairs(freq) do ks[#ks + 1] = k end
table.sort(ks)
for _, k in ipairs(ks) do io.write(k, "=", freq[k], " ") end
print()
