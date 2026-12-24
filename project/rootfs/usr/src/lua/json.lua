-- json.lua: JSON to Lua tables and back, and a round trip through a file.
--   lua /usr/src/lua/json.lua            the demonstration
--   package.path = "/usr/src/lua/?.lua;" .. package.path
--   local json = require("json")         as a module: json.encode, json.decode

local json = {}

local escapes = { ['"'] = '\\"', ["\\"] = "\\\\", ["\b"] = "\\b", ["\f"] = "\\f", ["\n"] = "\\n", ["\r"] = "\\r", ["\t"] = "\\t" }

local function encode_string(s)
    return '"' .. s:gsub('[%c"\\]', function(c) return escapes[c] or string.format("\\u%04x", c:byte()) end) .. '"'
end

local function is_array(t)
    local n = 0
    for k in pairs(t) do
        if math.type(k) ~= "integer" or k < 1 then return false end
        n = n + 1
    end
    for i = 1, n do if t[i] == nil then return false end end
    return true, n
end

function json.encode(v, indent, level)
    level = level or 0
    local t = type(v)
    if v == nil or v == json.null then return "null" end
    if t == "boolean" then return tostring(v) end
    if t == "number" then
        if v ~= v or v == math.huge or v == -math.huge then error("cannot encode " .. tostring(v)) end
        return math.type(v) == "integer" and tostring(v) or string.format("%.14g", v)
    end
    if t == "string" then return encode_string(v) end
    if t ~= "table" then error("cannot encode a " .. t) end
    local nl, pad, pad2 = "", "", ""
    if indent then
        nl = "\n"
        pad = string.rep(indent, level)
        pad2 = string.rep(indent, level + 1)
    end
    local arr, n = is_array(v)
    local parts = {}
    if arr then
        if n == 0 then return "[]" end
        for i = 1, n do parts[i] = pad2 .. json.encode(v[i], indent, level + 1) end
        return "[" .. nl .. table.concat(parts, "," .. nl) .. nl .. pad .. "]"
    end
    local keys = {}
    for k in pairs(v) do keys[#keys + 1] = tostring(k) end
    table.sort(keys)
    for _, k in ipairs(keys) do
        local val = v[k]
        if val == nil then val = v[tonumber(k)] end
        parts[#parts + 1] = pad2 .. encode_string(k) .. ":" .. (indent and " " or "") .. json.encode(val, indent, level + 1)
    end
    return "{" .. nl .. table.concat(parts, "," .. nl) .. nl .. pad .. "}"
end

json.null = setmetatable({}, { __tostring = function() return "null" end })

function json.decode(s)
    local pos = 1
    local function fail(msg) error(string.format("json: %s at position %d", msg, pos), 0) end
    local function skip() pos = s:find("[^ \t\r\n]", pos) or #s + 1 end
    local value
    local function str()
        local out = {}
        pos = pos + 1
        while true do
            local a, b = s:find('["\\]', pos)
            if not a then fail("unterminated string") end
            out[#out + 1] = s:sub(pos, a - 1)
            if s:sub(a, a) == '"' then pos = a + 1; break end
            local e = s:sub(a + 1, a + 1)
            if e == "u" then
                local hex = s:sub(a + 2, a + 5)
                if not hex:match("^%x%x%x%x$") then fail("bad \\u escape") end
                out[#out + 1] = utf8.char(tonumber(hex, 16))
                pos = a + 6
            else
                local map = { b = "\b", f = "\f", n = "\n", r = "\r", t = "\t", ['"'] = '"', ["\\"] = "\\", ["/"] = "/" }
                if not map[e] then fail("bad escape") end
                out[#out + 1] = map[e]
                pos = a + 2
            end
        end
        return table.concat(out)
    end
    function value()
        skip()
        local c = s:sub(pos, pos)
        if c == "{" then
            local obj = {}
            pos = pos + 1
            skip()
            if s:sub(pos, pos) == "}" then pos = pos + 1; return obj end
            while true do
                skip()
                if s:sub(pos, pos) ~= '"' then fail("a key expected") end
                local k = str()
                skip()
                if s:sub(pos, pos) ~= ":" then fail("':' expected") end
                pos = pos + 1
                obj[k] = value()
                skip()
                local d = s:sub(pos, pos)
                pos = pos + 1
                if d == "}" then return obj end
                if d ~= "," then fail("',' or '}' expected") end
            end
        elseif c == "[" then
            local arr = {}
            pos = pos + 1
            skip()
            if s:sub(pos, pos) == "]" then pos = pos + 1; return arr end
            while true do
                arr[#arr + 1] = value()
                skip()
                local d = s:sub(pos, pos)
                pos = pos + 1
                if d == "]" then return arr end
                if d ~= "," then fail("',' or ']' expected") end
            end
        elseif c == '"' then
            return str()
        elseif s:find("^true", pos) then pos = pos + 4; return true
        elseif s:find("^false", pos) then pos = pos + 5; return false
        elseif s:find("^null", pos) then pos = pos + 4; return json.null
        end
        local num = s:match("^-?%d+%.?%d*[eE]?[-+]?%d*", pos)
        if not num or #num == 0 then fail("unexpected '" .. c .. "'") end
        pos = pos + #num
        local v = tonumber(num)
        return math.tointeger(v) or v
    end
    local v = value()
    skip()
    if pos <= #s then fail("trailing characters") end
    return v
end

-- run as a program (not required as a module): a round trip through a file
if select("#", ...) == 0 and arg and arg[0] and arg[0]:match("json%.lua$") then
    local data = {
        name = "nyrf",
        languages = { "C", "Lua", "Python" },
        version = { major = 5, minor = 4 },
        pi = math.pi,
        ok = true,
        nothing = json.null,
        text = "quotes \" and \\ and a\nnewline, and \u{20AC}",
    }
    local text = json.encode(data, "  ")
    print(text)
    local path = "/tmp/roundtrip.json"
    local f = assert(io.open(path, "w"))
    f:write(text)
    f:close()
    f = assert(io.open(path, "r"))
    local back = json.decode(f:read("a"))
    f:close()
    os.remove(path)
    local same = json.encode(back, "  ") == text
    print("round trip through " .. path .. ": " .. (same and "the same" or "DIFFERENT"))
    print("languages: " .. table.concat(back.languages, ", ") .. "; version " .. back.version.major .. "." .. back.version.minor)
    print(pcall(json.decode, '{"a": [1, 2,, 3]}'))
end

return json
