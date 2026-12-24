#!/bin/python
"""bench: how fast nyrf's Python does the usual things."""
import time


def timed(label, fn):
    start = time.perf_counter()
    result = fn()
    print(f"{label:28} {time.perf_counter() - start:7.3f} s   {result}")


def fib(n):
    return n if n < 2 else fib(n - 1) + fib(n - 2)


def loop():
    total = 0
    for i in range(1_000_000):
        total += i
    return total


def while_loop():
    i = total = 0
    while i < 1_000_000:
        total += i
        i += 1
    return total


def build_list():
    lst = []
    for i in range(100_000):
        lst.append(i * 2)
    return len(lst)


def comprehension():
    return len([i * i for i in range(100_000)])


def concat():
    s = ""
    for i in range(20_000):
        s += "x"
    return len(s)


def join():
    return len("".join(str(i) for i in range(100_000)))


def dict_build():
    d = {}
    for i in range(100_000):
        d[str(i)] = i
    return len(d)


def sort_numbers():
    import random
    random.seed(1)
    xs = [random.random() for _ in range(100_000)]
    xs.sort()
    return len(xs)


class Point:
    def __init__(self, x, y):
        self.x, self.y = x, y

    def norm2(self):
        return self.x * self.x + self.y * self.y


def objects():
    return sum(Point(i, i).norm2() for i in range(100_000))


def big_ints():
    f = 1
    for i in range(1, 1001):
        f *= i
    return len(str(f))


timed("fib(25), recursive", lambda: fib(25))
timed("1e6-step for loop", loop)
timed("1e6-step while loop", while_loop)
timed("list of 100k by append", build_list)
timed("list comprehension 100k", comprehension)
timed("20k string concatenations", concat)
timed("join of 100k strings", join)
timed("dict of 100k str keys", dict_build)
timed("sort 100k floats", sort_numbers)
timed("100k objects, a method each", objects)
timed("1000! (digits)", big_ints)
