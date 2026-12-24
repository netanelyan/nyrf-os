# Functions: arguments of every kind, closures, decorators, generators.
def f(a, b=2, *args, c=3, d, **kw):
    return (a, b, args, c, d, kw)

print(f(1, d=4))
print(f(1, 5, 6, 7, d=8, e=9))
print(f(*[1, 2, 3], **{"d": 4, "z": 0}))
print(f(1, 2, c=0, d=1))

def g(x, /, y, *, z):
    return x + y + z

print(g(1, 2, z=3), g(1, y=2, z=3))

def defaults(x, acc=[]):
    acc.append(x)
    return acc

print(defaults(1), defaults(2), defaults(3, []))

def counter():
    n = 0
    def inc(step=1):
        nonlocal n
        n += step
        return n
    return inc

c1, c2 = counter(), counter()
print(c1(), c1(), c1(10), c2())

total = 0
def add_global(v):
    global total
    total += v
    return total

add_global(5)
add_global(6)
print(total)

def make_adders():
    return [lambda x, i=i: x + i for i in range(3)]

print([fn(10) for fn in make_adders()])
late = [lambda: i for i in range(3)]
print([fn() for fn in late])

def outer():
    x = "outer"
    def middle():
        def inner():
            return x
        return inner()
    return middle()

print(outer())

def decorator(fn):
    def wrapper(*a, **k):
        return "<" + str(fn(*a, **k)) + ">"
    wrapper.__name__ = fn.__name__
    return wrapper

def repeat(n):
    def deco(fn):
        def wrapper(*a):
            return [fn(*a) for _ in range(n)]
        return wrapper
    return deco

@decorator
def hello(name):
    return "hi " + name

@repeat(3)
def one():
    return 1

@decorator
@repeat(2)
def two():
    return 2

print(hello("bob"), hello.__name__, one(), two())

def fact(n):
    return 1 if n <= 1 else n * fact(n - 1)

print(fact(10), fact(30))

def ackermann(m, n):
    if m == 0:
        return n + 1
    if n == 0:
        return ackermann(m - 1, 1)
    return ackermann(m - 1, ackermann(m, n - 1))

print(ackermann(2, 3))
square = lambda v: v * v
print(square(7), (lambda *a: sum(a))(1, 2, 3), (lambda **k: sorted(k))(b=1, a=2))
print(sorted([3, -1, 2], key=abs), list(map(lambda p: p[0] * p[1], [(1, 2), (3, 4)])))

def gen_squares(n):
    for i in range(n):
        yield i * i

def gen_chain():
    yield from gen_squares(3)
    yield from "ab"
    result = yield from sub()
    yield result

def sub():
    yield "s"
    return "done"

print(list(gen_squares(5)), list(gen_chain()))

def echo():
    received = []
    while True:
        x = yield len(received)
        if x is None:
            break
        received.append(x)
    yield received

e = echo()
print(next(e), e.send("a"), e.send("b"), e.send(None))

def fibs():
    a, b = 0, 1
    while True:
        yield a
        a, b = b, a + b

it = fibs()
print([next(it) for _ in range(12)])

def limited():
    try:
        yield 1
        yield 2
    finally:
        print("cleanup")

for v in limited():
    print("got", v)
gen = limited()
print(next(gen))
gen.close()
print("closed")

def gen_ret():
    yield 1
    return 42

gr = gen_ret()
next(gr)
try:
    next(gr)
except StopIteration as stop:
    print("stop value", stop.value)

def thrower():
    try:
        yield 1
    except ValueError as err:
        yield "caught " + str(err)

th = thrower()
next(th)
print(th.throw(ValueError("boom")))
print(sum(x for x in range(100) if x % 7 == 0), list(x for x in "abc"))

def kwonly(*, flag=False):
    return flag

print(kwonly(), kwonly(flag=True))
try:
    kwonly(True)
except TypeError as err:
    print("TypeError:", err)
for call in (lambda: f(), lambda: g(1, 2, 3), lambda: f(1, d=2, a=3), lambda: hello()):
    try:
        call()
    except TypeError as err:
        print("TypeError:", err)

def annotated(x: int, y: str = "s") -> str:
    """A docstring."""
    return str(x) + y

print(annotated(1), annotated.__doc__, annotated.__name__)

def recursive_sum(lst):
    return sum(recursive_sum(x) if isinstance(x, list) else x for x in lst)

print(recursive_sum([1, [2, [3, [4]]], 5]))

def apply(fn, *args, **kwargs):
    return fn(*args, **kwargs)

print(apply(max, 1, 5, 3), apply(sorted, [3, 1], reverse=True), apply(dict, a=1))

def compose(*fns):
    def run(x):
        for fn in reversed(fns):
            x = fn(x)
        return x
    return run

print(compose(str, lambda x: x * 2, abs)(-21))
memo = {}
def fib_memo(n):
    if n in memo:
        return memo[n]
    memo[n] = n if n < 2 else fib_memo(n - 1) + fib_memo(n - 2)
    return memo[n]

print(fib_memo(80))

def deep(n):
    return 0 if n == 0 else 1 + deep(n - 1)

print(deep(900))
try:
    deep(100000)
except RecursionError as err:
    print("RecursionError:", err)

def scope_test():
    def do_local():
        spam = "local spam"
    def do_nonlocal():
        nonlocal spam
        spam = "nonlocal spam"
    def do_global():
        global spam
        spam = "global spam"
    spam = "test spam"
    do_local()
    print("After local assignment:", spam)
    do_nonlocal()
    print("After nonlocal assignment:", spam)
    do_global()
    print("After global assignment:", spam)

scope_test()
print("In global scope:", spam)
print((lambda: (yield))().__class__.__name__ if False else "lambda ok", callable(len), callable(1))
