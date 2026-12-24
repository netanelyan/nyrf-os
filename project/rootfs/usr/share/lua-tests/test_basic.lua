-- values, types, numbers and their conversions

print(type(nil), type(true), type(1), type(1.5), type("s"), type({}), type(print), type(type))
print(1, 1.0, -0.0, 1e100, 1e15, 1e16, 123456789012, 2^63, -2^63, 2^53)
print(0.1, 0.2, 0.1 + 0.2, 1/3, 2/3, 100/3, 3.14159265358979)
print(1e-5, 1e-4, 123e-7, 5e-324, 1.7976931348623157e308)
print(math.huge, -math.huge, math.pi, -math.pi)
print(0x10, 0xff, 0XA, 0x7fffffffffffffff, 0xffffffffffffffff, 0x1p4, 0x.8, 0xA.8p1)
print(1 + 2, 1 + 2.0, 10 - 3, 4 * 5, 4 * 0.5, 7 / 2, 8 / 2, 2 ^ 10, 2 ^ 0.5)
print(7 // 2, -7 // 2, 7 // -2, 7.0 // 2, -7.5 // 2, 7 // 0.0, -7 // 0.0)
print(7 % 3, -7 % 3, 7 % -3, -7 % -3, 7.5 % 2, -7.5 % 2, 5 % math.huge, -5 % math.huge)
print(3 & 5, 3 | 5, 3 ~ 5, ~5, 1 << 62, 1 << 63, 1 << 64, -1 >> 1, 255 >> 4, 3.0 & 1)
print(math.maxinteger, math.mininteger, math.maxinteger + 1 == math.mininteger, -math.mininteger)
print(math.maxinteger * 2, math.mininteger // -1, math.mininteger % -1)
print(1 == 1.0, 1 < 1.5, 2^53 == 2^53 + 1, math.maxinteger + 0.0 == math.maxinteger)
print(math.maxinteger < math.huge, math.mininteger > -math.huge, 1 < 0/0, 0/0 == 0/0)
print(-2^63 == math.mininteger, 2^63 > math.maxinteger, 9007199254740993 < 9007199254740992.0)
print("10" + 1, "3.5" * 2, "0x10" + 0, 10 .. "", 1.5 .. "|", 2^63 .. "", -0.0 .. "")
print("10" < "9", "a" < "b", "abc" < "abd", "" < "a", "Z" < "a", "a\0b" < "a\0c")
print(tonumber("42"), tonumber("  42  "), tonumber("4.2e1"), tonumber("0x2A"), tonumber("2A", 16))
print(tonumber("z", 36), tonumber("777", 8), tonumber("1010", 2), tonumber("-ff", 16), tonumber("8", 8))
print(tonumber(""), tonumber("abc"), tonumber("1e"), tonumber("0x"), tonumber(" "), tonumber("1 2"))
print(tonumber("inf"), tonumber("nan"), tonumber(nil == nil), tonumber("9223372036854775808"))
print(math.type(tonumber("9223372036854775807")), math.type(tonumber("1e1")), tonumber(".5"), tonumber("5."))
print(tostring(nil), tostring(false), tostring(123), tostring(-1.25), tostring("x"))
print(#"hello", #"", #"\0\0\0", #"\u{10FFFF}")
print(not nil, not false, not 0, not "", nil and 1, false or "default", 1 and 2, nil or false)
print(1 and nil, false and error("never"), true or error("never"))
local a, b, c = 1, 2
print(a, b, c)
a, b = b, a
print(a, b)
local t = { 1, 2, 3 }
local i = 1
i, t[i] = i + 1, 20
print(i, t[1], t[2])
print(math.type(3), math.type(3.0), math.type("3"), math.type(nil))
print(3 == 3.0, math.tointeger(3.0), math.tointeger(3.5), math.tointeger("8"), math.tointeger(2^62))
print(string.format("%.17g", 0.1), string.format("%.0f", 0.5), string.format("%.0f", 1.5), string.format("%.0f", 2.5))
print(100000000000000, 1e14, 123456.789e3, 2^24, 2.5e-3)
print(-(-3), - -3, -(2^63), 10 // 3 * 3 + 10 % 3)
print(2 ^ 3 ^ 2, -2 ^ 2, (2 ^ 3) ^ 2, 1 .. 2 .. 3, "a" .. "b" .. "c" == "abc")
print(1 + 2 * 3 - 4 / 2, (1 + 2) * 3, 7 - 3 - 2, 2 * 3 % 4, 1 < 2 == true, not 1 == 2)
print(5 > 3 and "yes" or "no", nil == false, 0 == false, "" == false)
local big = 1
for _ = 1, 62 do big = big * 2 end
print(big, big * 2, big * 4)
print(string.rep("=", 20))
print(0.1 + 0.7, 3 * 1.1, 1e21, 1e22, 123456789.0, 0.000001, 1234567890123456)
