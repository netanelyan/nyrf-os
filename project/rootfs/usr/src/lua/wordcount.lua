-- wordcount.lua: lines, words and characters of files, and the most common words.
--   lua /usr/src/lua/wordcount.lua file...      (or: some-command | lua wordcount.lua)

local function count(text, freq)
    local lines = select(2, text:gsub("\n", "\n"))
    if #text > 0 and text:sub(-1) ~= "\n" then lines = lines + 1 end
    local words = 0
    for w in text:gmatch("%S+") do
        words = words + 1
        local key = w:lower():gsub("[^%w']", "")
        if #key > 0 then freq[key] = (freq[key] or 0) + 1 end
    end
    return lines, words, #text
end

local freq = {}
local tl, tw, tc = 0, 0, 0
local files = { ... }
if #files == 0 then
    local l, w, c = count(io.read("a"), freq)
    print(string.format("%7d %7d %7d", l, w, c))
    tl, tw, tc = l, w, c
else
    for _, name in ipairs(files) do
        local f, err = io.open(name, "r")
        if not f then
            io.stderr:write("wordcount: ", err, "\n")
        else
            local l, w, c = count(f:read("a"), freq)
            f:close()
            print(string.format("%7d %7d %7d %s", l, w, c, name))
            tl, tw, tc = tl + l, tw + w, tc + c
        end
    end
    if #files > 1 then print(string.format("%7d %7d %7d total", tl, tw, tc)) end
end

local list = {}
for w, n in pairs(freq) do list[#list + 1] = { w = w, n = n } end
table.sort(list, function(a, b) if a.n ~= b.n then return a.n > b.n end return a.w < b.w end)
if #list > 0 then
    print("most common:")
    for i = 1, math.min(10, #list) do
        print(string.format("  %-16s %d", list[i].w, list[i].n))
    end
end
