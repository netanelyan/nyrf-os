# The rest of the language: match, eval and exec, scopes, iteration
# protocols, and programs a person would write.
def describe(x):
    match x:
        case 0:
            return "zero"
        case 1 | 2 | 3:
            return "small"
        case int(n) if n < 0:
            return f"negative {n}"
        case int() | float():
            return "number"
        case "":
            return "empty string"
        case str(s):
            return f"string {s!r}"
        case [] :
            return "empty list"
        case [first, *rest]:
            return f"list starting {first} with {len(rest)} more"
        case {"type": "point", "x": px, "y": py}:
            return f"point {px},{py}"
        case {"type": t, **others}:
            return f"typed {t} {sorted(others)}"
        case (a, b):
            return f"pair {a} {b}"
        case None:
            return "none"
        case _:
            return "something else"


for v in [0, 2, -5, 7, 2.5, "", "hi", [], [1, 2, 3], {"type": "point", "x": 1, "y": 2}, {"type": "z", "k": 1}, (1, 2), None, {1}]:
    print(describe(v))


class Pt:
    __match_args__ = ("x", "y")

    def __init__(self, x, y):
        self.x, self.y = x, y


def where(p):
    match p:
        case Pt(0, 0):
            return "origin"
        case Pt(x=0, y=y):
            return f"on y axis at {y}"
        case Pt(x, 0):
            return f"on x axis at {x}"
        case Pt(x, y) if x == y:
            return "diagonal"
        case Pt():
            return "elsewhere"


print([where(p) for p in (Pt(0, 0), Pt(0, 5), Pt(3, 0), Pt(2, 2), Pt(1, 9))])
cmd = "go north"
match cmd.split():
    case ["go", direction]:
        print("going", direction)
    case ["quit"]:
        print("quit")
print(eval("1 + 2 * 3"), eval("x * 2", {"x": 21}), eval("[i for i in range(3)]"))
ns = {}
exec("def f(n):\n    return n * n\nresult = f(7)", ns)
print(ns["result"], ns["f"](3), "f" in ns)
code = compile("a + b", "<expr>", "eval")
print(eval(code, {"a": 1, "b": 2}))
g = 10


def show_scopes():
    l = 1
    return sorted(locals()), "g" in globals()


print(show_scopes())


class Chain:
    def __init__(self, v=0):
        self.v = v

    def add(self, n):
        return Chain(self.v + n)

    def __repr__(self):
        return f"Chain({self.v})"


print(Chain().add(1).add(2).add(3))


def primes_upto(n):
    sieve = [True] * (n + 1)
    sieve[0] = sieve[1] = False
    for i in range(2, int(n ** 0.5) + 1):
        if sieve[i]:
            sieve[i * i:n + 1:i] = [False] * len(range(i * i, n + 1, i))
    return [i for i, ok in enumerate(sieve) if ok]


print(primes_upto(60), len(primes_upto(10000)))


def quicksort(xs):
    if len(xs) <= 1:
        return xs
    pivot, *rest = xs
    return quicksort([x for x in rest if x < pivot]) + [pivot] + quicksort([x for x in rest if x >= pivot])


print(quicksort([5, 3, 8, 1, 9, 2, 7]))


def hanoi(n, a="A", b="B", c="C", moves=None):
    if moves is None:
        moves = []
    if n:
        hanoi(n - 1, a, c, b, moves)
        moves.append((a, c))
        hanoi(n - 1, b, a, c, moves)
    return moves


print(len(hanoi(10)), hanoi(2))


def word_freq(text):
    freq = {}
    for w in text.lower().replace(".", "").replace(",", "").split():
        freq[w] = freq.get(w, 0) + 1
    return sorted(freq.items(), key=lambda kv: (-kv[1], kv[0]))[:3]


print(word_freq("The cat sat. The cat ran, the dog sat."))


class Matrix:
    def __init__(self, rows):
        self.rows = rows

    def __matmul__(self, o):
        return Matrix([[sum(a * b for a, b in zip(r, c)) for c in zip(*o.rows)] for r in self.rows])

    def __repr__(self):
        return f"Matrix({self.rows})"


print(Matrix([[1, 2], [3, 4]]) @ Matrix([[5, 6], [7, 8]]))


def collatz(n):
    steps = 0
    while n != 1:
        n = n // 2 if n % 2 == 0 else 3 * n + 1
        steps += 1
    return steps


print(max(range(1, 1000), key=collatz), collatz(27))
binary = lambda n: bin(n)[2:]
print([binary(i) for i in range(6)], int("101010", 2), f"{42:b}", f"{0xff:o}")
print(sum(1 for _ in filter(str.isupper, "Hello World ABC")), "".join(c for c in "a1b2c3" if c.isdigit()))
it = iter([1, 2, 3])
print(next(it), list(it), next(it, "done"))
print(list(iter(iter([4, 5]).__next__, 5)), all(map(bool, [1, 2])), list(zip(range(3), "abc", [True] * 3)))
nested = [[1, [2, 3]], [4, [5, [6]]]]


def flatten(x):
    for item in x:
        if isinstance(item, list):
            yield from flatten(item)
        else:
            yield item


print(list(flatten(nested)))
d = {"b": 2, "a": 1, "c": 3}
print(sorted(d), sorted(d, key=d.get, reverse=True), min(d.items(), key=lambda kv: kv[1]), {v: k for k, v in d.items()})
s = "racecar"
print(s == s[::-1], "".join(sorted(set("hello"))), s.count("a"), {c: s.count(c) for c in sorted(set(s))})
a = 5
b = 10
a, b = b, a
print(a, b, a if a > b else b, [a, b][a < b])
x = 0
while True:
    x += 1
    if x % 7 == 0:
        break
else:
    print("never")
for i in range(3):
    pass
else:
    print("loop finished", i)
print(x, [n for n in range(10) if n % 2 if n % 3])
print(str(1 / 3)[:6], f"{1 / 3:.4f}", round(1 / 3, 3), int("42") + float("0.5"), divmod(-7, 2))
values = [3, 1, 4, 1, 5, 9, 2, 6, 5, 3]
print(sorted(values)[len(values) // 2], sum(values) / len(values), max(values) - min(values), sorted(set(values))[-3:])
total = 0
for i in range(1, 101):
    if i % 3 == 0 or i % 5 == 0:
        total += i
print(total)
print(2 ** 64, 10 ** 18 + 1, (10 ** 20) // 3, -(10 ** 20) // 3, (2 ** 100) % 97, pow(3, 200, 1000), hex(2 ** 80))
fact = 1
for k in range(1, 51):
    fact *= k
print(fact, str(fact).count("0"))
grid = ["#..", ".#.", "..#"]
print([(r, c) for r, row in enumerate(grid) for c, ch in enumerate(row) if ch == "#"])
print("done")
