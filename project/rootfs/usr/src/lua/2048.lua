-- 2048.lua: slide the tiles with the arrows (or w a s d); equal tiles join.
-- r starts again, q quits. Keys come one at a time from nyrf.getkey, and
-- the board is drawn with the terminal's escapes, in the middle of it.
--   lua /usr/src/lua/2048.lua

local N = 4
local board, score, best, won = {}, 0, 0, false

local colours = {
    [2] = "48;5;255;38;5;0", [4] = "48;5;254;38;5;0", [8] = "48;5;215;38;5;0", [16] = "48;5;209;38;5;0",
    [32] = "48;5;203;38;5;15", [64] = "48;5;196;38;5;15", [128] = "48;5;228;38;5;0", [256] = "48;5;227;38;5;0",
    [512] = "48;5;226;38;5;0", [1024] = "48;5;220;38;5;0", [2048] = "48;5;214;38;5;0",
}

local function empty_cells()
    local cells = {}
    for r = 1, N do for c = 1, N do if board[r][c] == 0 then cells[#cells + 1] = { r, c } end end end
    return cells
end

local function add_tile()
    local cells = empty_cells()
    if #cells == 0 then return end
    local cell = cells[math.random(#cells)]
    board[cell[1]][cell[2]] = math.random() < 0.9 and 2 or 4
end

local function reset()
    for r = 1, N do
        board[r] = {}
        for c = 1, N do board[r][c] = 0 end
    end
    score, won = 0, false
    add_tile()
    add_tile()
end

-- One row slid to the left: the new row, and whether anything moved.
local function slide(row)
    local tiles = {}
    for _, v in ipairs(row) do if v ~= 0 then tiles[#tiles + 1] = v end end
    local out, i = {}, 1
    while i <= #tiles do
        if tiles[i] == tiles[i + 1] then
            local v = tiles[i] * 2
            out[#out + 1] = v
            score = score + v
            if v == 2048 then won = true end
            i = i + 2
        else
            out[#out + 1] = tiles[i]
            i = i + 1
        end
    end
    while #out < N do out[#out + 1] = 0 end
    local moved = false
    for k = 1, N do if out[k] ~= row[k] then moved = true end end
    return out, moved
end

-- Reading a line of the board in direction d, and writing it back.
local function line(d, i)
    local cells = {}
    for k = 1, N do
        if d == "left" then cells[k] = { i, k }
        elseif d == "right" then cells[k] = { i, N + 1 - k }
        elseif d == "up" then cells[k] = { k, i }
        else cells[k] = { N + 1 - k, i } end
    end
    return cells
end

local function move(d)
    local any = false
    for i = 1, N do
        local cells = line(d, i)
        local row = {}
        for k, cell in ipairs(cells) do row[k] = board[cell[1]][cell[2]] end
        local out, moved = slide(row)
        if moved then
            any = true
            for k, cell in ipairs(cells) do board[cell[1]][cell[2]] = out[k] end
        end
    end
    if any then add_tile() end
    if score > best then best = score end
    return any
end

local function can_move()
    if #empty_cells() > 0 then return true end
    for r = 1, N do
        for c = 1, N do
            local v = board[r][c]
            if (c < N and board[r][c + 1] == v) or (r < N and board[r + 1][c] == v) then return true end
        end
    end
    return false
end

local function draw(message)
    local cols, rows = nyrf.termsize()
    local w, h = N * 7 + 1, N * 4 + 4
    local x0 = math.max(1, (cols - w) // 2)
    local y0 = math.max(1, (rows - h) // 2)
    local out = { "\27[2J" }
    local function at(y, x, s) out[#out + 1] = string.format("\27[%d;%dH%s", y, x, s) end
    at(y0, x0, string.format("\27[1m2048\27[0m   score %d   best %d", score, best))
    for r = 1, N do
        for line_ = 0, 2 do
            local parts = {}
            for c = 1, N do
                local v = board[r][c]
                local text = line_ == 1 and (v > 0 and tostring(v) or "") or ""
                local cell = string.rep(" ", (6 - #text) // 2) .. text
                cell = cell .. string.rep(" ", 6 - #cell)
                local colour = v == 0 and "48;5;238" or colours[v] or "48;5;201;38;5;15"
                parts[#parts + 1] = "\27[" .. colour .. "m" .. cell .. "\27[0m"
            end
            at(y0 + 2 + (r - 1) * 4 + line_, x0, " " .. table.concat(parts, " "))
        end
    end
    at(y0 + 2 + N * 4, x0, message or "arrows or w a s d move   r again   q quits")
    io.write(table.concat(out))
    io.flush()
end

math.randomseed(os.time(), math.floor(os.clock() * 1e6))
reset()
io.write("\27[?1049h\27[?25l")
local message
while true do
    draw(message)
    message = nil
    local k = nyrf.getkey()
    local d
    if k == nyrf.KEY_LEFT or k == ("a"):byte() then d = "left"
    elseif k == nyrf.KEY_RIGHT or k == ("d"):byte() then d = "right"
    elseif k == nyrf.KEY_UP or k == ("w"):byte() then d = "up"
    elseif k == nyrf.KEY_DOWN or k == ("s"):byte() then d = "down"
    elseif k == ("r"):byte() then reset()
    elseif k == ("q"):byte() or k == 27 then break
    end
    if d then
        move(d)
        if won then message = "2048! keep going, or r for a new game" end
        if not can_move() then message = "no moves left: r for a new game, q quits" end
    end
end
io.write("\27[?25h\27[?1049l")
print("2048: score " .. score .. ", best " .. best)
