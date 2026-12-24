-- sieve.lua: the primes below n, by Eratosthenes' sieve, and how long it took.
--   lua /usr/src/lua/sieve.lua [n]

local n = tonumber(arg and arg[1]) or 1000000
local t0 = os.clock()
local composite = {}
local count, last = 0, 0
for i = 2, n do
    if not composite[i] then
        count, last = count + 1, i
        for j = i * i, n, i do composite[j] = true end
    end
end
print(string.format("%d primes below %d, the largest %d (%.2f s)", count, n, last, os.clock() - t0))
local first = {}
for i = 2, 100 do if not composite[i] then first[#first + 1] = i end end
print(table.concat(first, " "))
