# Numbers: int (small and big), bool, float, and the operators on them.
print(1 + 2, 7 - 10, 6 * 7, 7 / 2, 7 // 2, 7 % 3, 2 ** 10)
print(-7 // 2, -7 % 2, 7 // -2, 7 % -2, -7 // -2, -7 % -2)
print(divmod(17, 5), divmod(-17, 5), divmod(17.5, 5), divmod(-1, 3))
print(2 ** 100, 2 ** 64 - 1, -(2 ** 70), 10 ** 30 // 7, 10 ** 30 % 7)
print(3 ** 40 * 5 ** 20, (2 ** 100) // (2 ** 50), (2 ** 100) >> 90, 1 << 70)
big = 123456789012345678901234567890
print(big * big, big - big, big // 12345, big % 12345, -big // 7, -big % 7)
print(int("123456789012345678901234567890") + 1, str(2 ** 128), hex(2 ** 64), bin(255), oct(64))
print(int("ff", 16), int("0x1F", 16), int("777", 8), int("0b101", 0), int("  42  "), int("-17"), int("1_000"))
print(int(3.9), int(-3.9), int(True), float(3), float("1.5"), float("-inf"), float("  2.5e3 "))
print(round(2.5), round(3.5), round(-2.5), round(2.675, 2), round(1234.5678, -2), round(7), round(15, -1))
print(abs(-5), abs(-2.5), abs(0), pow(2, 10), pow(2, 10, 1000), pow(3, -1, 7), pow(2.0, 0.5))
print(1 / 3, 2 / 3, 0.1 + 0.2, 1e16, 1e-5, 123456789.0, 1.5e300 * 1e10, -0.0, 3.0)
print(float("nan") == float("nan"), 0.1 + 0.2 == 0.3, abs(0.1 + 0.2 - 0.3) < 1e-9)
print(10 / 4, 10 // 4.0, 10 % 4.5, -10 % 4.5, 2 ** -1, 2 ** 0.5, (-8) ** 2)
print(True + True, True * 10, False - 1, True / 2, int(False), bool(0), bool(3), bool(""), bool("x"))
print(3 < 5, 3 <= 3, 3 > 5, 3 == 3.0, 3 != 4, 1 < 2 < 3, 1 < 3 < 2, 2 == 2 == 2.0)
print(5 & 3, 5 | 3, 5 ^ 3, ~5, -5 & 0xFF, -1 >> 3, 1 << 3, 255 >> 4)
print((2 ** 70) & (2 ** 69 + 1), (2 ** 70) | 1, -(2 ** 70) >> 60, ~(2 ** 70))
print(max(3, 7, 2), min(3, 7, 2), max([1.5, 2, -1]), min("b", "a", "c"), sum([1, 2, 3]), sum([0.5, 0.25]))
print(sum(range(101)), sum([], 10), sum([[1], [2]], []))
print((255).bit_length(), (2 ** 100).bit_length(), (-1).bit_length(), (10).to_bytes(2, "big"))
print(int.from_bytes(b"\x01\x00", "big"), int.from_bytes(b"\x01\x00", "little"), (1024).to_bytes(4, "little"))
print((3.5).is_integer(), (4.0).is_integer(), (0.75).as_integer_ratio(), (6).as_integer_ratio())
print(hash(1) == hash(1.0), hash(True) == hash(1), hash(2 ** 61) == hash(float(2 ** 61)))
print(float(2 ** 100), int(1e20), int(-1e15), float(10 ** 20), 2 ** 53 + 1.0)
print(7 .real, (3.5).real, (2).conjugate(), 1e400, -1e400, 1e400 - 1e400)
x = 10
x += 5
x -= 3
x *= 2
x //= 5
x **= 3
x %= 50
x <<= 2
x |= 1
x ^= 8
print(x)
y = 1.5
y *= 4
y /= 3
print(y)
print(0.1, 0.5, 1.1, 2.675, 1 / 7, 100.0, 1e22, 1e21, 12345678901234567890.0, 5e-324)
print(repr(1.0), str(1e100), repr(-1.25e-10), 3.141592653589793)
print(int("0"), int("-0"), -0, 0 * -1, abs(-0.0))
print(isinstance(True, int), isinstance(1, float), type(1), type(1.0), type(True), type(2 ** 100))
print(1 if 0 else 2, 3 if [] else 4, "yes" if 5 > 3 else "no")
print((n := 5) * 2, n)
print([i ** 2 for i in range(-3, 4)], [i // 3 for i in range(-4, 5)], [i % 3 for i in range(-4, 5)])
a, b = 0, 1
for _ in range(90):
    a, b = b, a + b
print(a)
f = 1
for i in range(1, 31):
    f *= i
print(f, len(str(f)))
print(format(1234567.891, ","), format(0.5, "%"), format(42, "08b"), format(255, "#x"), format(-3.14159, "+.3f"))
print(complex_free := "ok")
print(1_000_000 * 3, 0x_ff, 0o17, 0b1010)
