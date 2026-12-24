-- string.format and number output

local f = string.format
print(f("%d %i %5d %-5d| %05d %+d % d", 42, -7, 3, 3, 42, 5, 5))
print(f("%x %X %#x %o %#o %08x", 255, 255, 255, 8, 8, 3054))
print(f("%x", -1), f("%d", math.mininteger), f("%d", 3.0), f("%5.2s|", "abc"))
print(f("%c%c%c", 76, 117, 97), f("%5c|%-3c|", 65, 66))
print(f("%f %.2f %.0f %10.3f %-10.1f| %+.1f", math.pi, math.pi, 2.5, -1.5, 1.25, 1))
print(f("%e %.2e %E %.0e", 12345.6789, 0.000123, 1e100, 5e-10))
print(f("%g %g %g %g %g %g", 100000, 1000000, 1e-4, 1e-5, 0.1, 2/3))
print(f("%.3g %.10g %#g %g %g", math.pi, 1/3, 1.0, 1e15, 123456789))
print(f("%g %g %g %f", math.huge, -math.huge, 0.0, -0.0))
print(f("%.14g", 0.1), f("%.17g", 0.1), f("%.20f", 0.1), f("%.3f", 2.0005), f("%.2f", 2.675))
print(f("%5.1f|%-8.3e|%08.2f", 3.14159, 2.5, -3.14159))
print(f("%s %s %s %s", 1, 1.5, true, nil), f("%10s|%-10s|", "hi", "hi"), f("%.3s", "abcdef"))
print(f("%%"), f("100%%"), f("%s%%", 50))
print(f("%q", "a\tb"), f("%q", 1), f("%q", 0.5), f("%q", math.huge), f("%q", -math.huge))
print(f("[%5s][%-5s][%05d]", "x", "y", -12))
print(f("%a", 1), f("%a", 0.5), f("%a", -2.25), f("%A", 255.0))
print(pcall(f, "%d", 1.5))
print(pcall(f, "%z", 1))
print(pcall(f, "%d"))
print(pcall(f, "%10.123f", 1))
print(f("%s", setmetatable({}, { __tostring = function() return "custom!" end })))
print(f("%-6s|%6.2f|%3d", "name", 12.3456, 7))
for _, v in ipairs({ 0, 1, -1, 12.5, 1e-10, 123456789012, 2^63, 0.30000000000000004 }) do
    io.write(f("%g|%.3f|%e", v, v, v), "\n")
end

-- tostring of floats, %.14g as Lua does
for _, v in ipairs({ 1e14, 1e15, 1e16, 0.1, 1/7, 100 * 1.1, 3.0, -3.0, 2^-1074, 1e300 * 1e10 }) do
    io.write(tostring(v), " ")
end
print()
-- io.write writes floats with %.14g, without the ".0"
io.write(1.0, " ", 2.5, " ", 10 / 2, " ", 7, "\n")
-- integer and float keys print differently
print(3, 3.0, -0.0, 1e2, 2^31, math.tointeger(2^31))
print(string.format("%d", 2^31), string.format("%.0f", 2^63), string.format("%.1f", 0.05), string.format("%.1f", 0.25))
print(string.format("%5.3s|", "abcdef"), string.format("%-5d|", -3), string.format("% 5d|", 3))
