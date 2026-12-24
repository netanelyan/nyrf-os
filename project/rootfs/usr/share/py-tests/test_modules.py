# The modules: math, random, time, sys, os, json, collections, itertools,
# functools, and the ones written in Python.
import math
import random
import time
import sys
import os
import json
import string
from collections import Counter, defaultdict, deque, namedtuple, OrderedDict
import itertools
import functools
from functools import reduce, partial, lru_cache

print(math.sqrt(16), math.sqrt(2), math.pi, math.e, math.tau, math.inf, -math.inf)
print(math.floor(3.7), math.ceil(3.2), math.trunc(-3.7), math.floor(-3.5), math.ceil(-3.5), type(math.floor(2.5)))
print(math.factorial(20), math.gcd(48, 18), math.gcd(0, 5), math.lcm(4, 6), math.isqrt(99), math.comb(10, 3), math.perm(5, 2))
print(math.exp(1), math.log(math.e), math.log(100, 10), math.log2(1024), math.log10(1000), math.log(2), math.exp(0.5))
print(math.sin(0), math.cos(0), math.sin(math.pi / 2), math.tan(math.pi / 4), math.atan2(1, 1), math.degrees(math.pi), math.radians(180))
print(math.sin(1), math.cos(1), math.tan(1), math.asin(0.5), math.acos(0.5), math.atan(1))
print(math.hypot(3, 4), math.fabs(-2), math.fmod(7, 3), math.copysign(3, -0.0), math.pow(2, 10), math.pow(2, 0.5))
print(math.isfinite(1.0), math.isinf(math.inf), math.isnan(math.nan), math.isclose(0.1 + 0.2, 0.3), math.fsum([0.1] * 10), sum([0.1] * 10))
print(math.modf(3.5), math.frexp(8.0), math.ldexp(0.5, 4), math.prod([1, 2, 3, 4]), math.dist((0, 0), (3, 4)))
print(math.log(2 ** 1000), math.sqrt(10 ** 20), 10 ** 0.5, 2 ** 0.5, 1.1 ** 10, 3 ** -2)
try:
    math.sqrt(-1)
except ValueError as e:
    print("ValueError", e)
random.seed(42)
r = [random.random() for _ in range(5)]
print(all(0 <= x < 1 for x in r), len(set(r)))
ints = [random.randint(1, 6) for _ in range(200)]
print(min(ints) >= 1, max(ints) <= 6, len(set(ints)) == 6)
deck = list(range(20))
random.shuffle(deck)
print(sorted(deck) == list(range(20)), random.choice("abc") in "abc", len(random.sample(range(100), 10)))
print(all(2 <= random.uniform(2, 3) <= 3 for _ in range(10)), random.randrange(0, 10, 5) in (0, 5))
random.seed(7)
a1 = [random.random() for _ in range(3)]
random.seed(7)
a2 = [random.random() for _ in range(3)]
print(a1 == a2)
t0 = time.time()
p0 = time.perf_counter()
time.sleep(0.01)
print(time.time() >= t0, time.perf_counter() - p0 >= 0.009, isinstance(time.time(), float))
print(time.strftime("%Y-%m-%d", time.gmtime(0)), time.gmtime(86400 * 365).tm_year, time.strftime("%H:%M:%S", time.gmtime(3661)))
print(type(sys.argv), sys.maxsize > 2 ** 32, sys.version_info[0], isinstance(sys.path, list), sys.getrecursionlimit() >= 1000)
sys.stdout.write("written directly\n")
print(os.path.join("a", "b", "c.txt"), os.path.join("/x", "/y"), os.path.basename("/a/b/c.py"), os.path.dirname("/a/b/c.py"))
print(os.path.splitext("file.tar.gz"), os.path.splitext(".hidden"), os.path.split("/a/b"), os.path.normpath("/a/./b/../c"))
print(os.path.isabs("/x"), os.path.isabs("x"), os.sep, os.path.exists("/no/such/path"))
data = {"name": "nyrf", "version": 1, "tags": ["os", "python"], "ok": True, "none": None, "pi": 3.14, "nested": {"a": [1, 2]}}
text = json.dumps(data)
print(text)
print(json.loads(text) == data, json.dumps(data, indent=2, sort_keys=True))
print(json.dumps([1, "two", 3.0, False]), json.dumps("é\n\"q\""), json.dumps("é", ensure_ascii=False), json.dumps({"a": 1}, separators=(",", ":")))
print(json.loads('{"x": [1, 2.5, "s", null, true, false], "y": {"z": -1e3}}'), json.loads("123"), json.loads('"\\u00e9\\n"'))
try:
    json.loads("{bad json}")
except json.JSONDecodeError as e:
    print("JSONDecodeError", e)
try:
    json.dumps({1, 2})
except TypeError as e:
    print("TypeError", e)
print(string.ascii_lowercase, string.digits, string.punctuation[:5], string.capwords("hello wide world"))
c = Counter("mississippi")
print(c, c["s"], c["z"], c.most_common(2), sorted(c.elements()), c.total())
c2 = Counter(a=3, b=1)
c2.update("aab")
print(c2, c2 + Counter(a=1), c2 - Counter(a=4), Counter([1, 2, 2]) == Counter({2: 2, 1: 1}))
dd = defaultdict(list)
for k, v in [("a", 1), ("b", 2), ("a", 3)]:
    dd[k].append(v)
print(dd, dict(dd), dd["missing"], len(dd))
di = defaultdict(int)
for ch in "hello":
    di[ch] += 1
print(sorted(di.items()))
q = deque([1, 2, 3])
q.append(4)
q.appendleft(0)
print(q, q.popleft(), q.pop(), q, len(q), q[0], q[-1], list(reversed(q)))
q.rotate(1)
print(q, deque(range(5), maxlen=3), 2 in q)
Point = namedtuple("Point", ["x", "y"])
p = Point(1, y=2)
print(p, p.x, p.y, p[0], p == (1, 2), p._asdict(), p._replace(x=10), Point._fields, Point._make([5, 6]))
x, y = p
print(x + y, isinstance(p, tuple), len(p), hash(p) == hash((1, 2)))
od = OrderedDict([("b", 2), ("a", 1)])
od.move_to_end("b")
print(od, list(od), od.popitem(last=False))
print(list(itertools.islice(itertools.count(10, 2), 5)), list(itertools.chain([1, 2], "ab")), list(itertools.chain.from_iterable([[1], [2, 3]])))
print(list(itertools.product("ab", [1, 2])), list(itertools.permutations([1, 2, 3], 2)), list(itertools.combinations("abcd", 2)))
print(list(itertools.combinations_with_replacement("ab", 2)), list(itertools.accumulate([1, 2, 3, 4])), list(itertools.accumulate([3, 1, 4], max)))
print([(k, list(g)) for k, g in itertools.groupby("aaabbc")], list(itertools.takewhile(lambda v: v < 3, [1, 2, 3, 1])), list(itertools.dropwhile(lambda v: v < 3, [1, 2, 3, 1])))
print(list(itertools.zip_longest("ab", [1, 2, 3], fillvalue="-")), list(itertools.repeat("x", 3)), list(itertools.islice(itertools.cycle("ab"), 5)))
print(list(itertools.starmap(pow, [(2, 3), (3, 2)])), list(itertools.pairwise([1, 2, 3])), list(itertools.compress("abcd", [1, 0, 1, 0])), list(itertools.batched(range(7), 3)))
print(reduce(lambda a, b: a * b, [1, 2, 3, 4, 5]), reduce(lambda a, b: a + b, [], 0), partial(int, base=2)("1010"), partial(pow, 2)(8))


@lru_cache(maxsize=None)
def fib(n):
    return n if n < 2 else fib(n - 1) + fib(n - 2)


print(fib(100), fib.cache_info().hits > 0)


@functools.wraps(fib)
def wrapper():
    pass


print(wrapper.__name__, sorted([3, 1, 2], key=functools.cmp_to_key(lambda a, b: b - a)))
from dataclasses import dataclass, field, asdict


@dataclass
class Item:
    name: str
    price: float = 0.0
    tags: list = field(default_factory=list)


@dataclass(order=True, frozen=True)
class Version:
    major: int
    minor: int = 0


it = Item("pen", 1.5)
it.tags.append("office")
print(it, it == Item("pen", 1.5, ["office"]), asdict(it), Version(1, 2) < Version(1, 3), sorted([Version(2), Version(1, 5)]))
try:
    Version(1).major = 3
except Exception as e:
    print(type(e).__name__)
from enum import Enum, IntEnum, auto


class Color(Enum):
    RED = 1
    GREEN = 2
    BLUE = auto()


class Level(IntEnum):
    LOW = 1
    HIGH = 2


print(Color.RED, repr(Color.GREEN), Color(2), Color["BLUE"], Color.BLUE.value, Color.RED.name, list(Color), len(Color))
print(Color.RED == Color.RED, Color.RED is Color(1), Color.RED in Color, Level.HIGH > Level.LOW, Level.LOW + 1, int(Level.HIGH))
from abc import ABC, abstractmethod


class Shape(ABC):
    @abstractmethod
    def area(self):
        pass


class Sq(Shape):
    def __init__(self, s):
        self.s = s

    def area(self):
        return self.s * self.s


print(Sq(3).area(), isinstance(Sq(1), Shape))
try:
    Shape()
except TypeError as e:
    print("TypeError", e)
import copy

orig = {"a": [1, 2], "b": {"c": 3}}
shallow = copy.copy(orig)
deep = copy.deepcopy(orig)
orig["a"].append(3)
print(shallow["a"], deep["a"], deep == {"a": [1, 2], "b": {"c": 3}})
import heapq

h = []
for v in [5, 1, 8, 3, 2]:
    heapq.heappush(h, v)
print([heapq.heappop(h) for _ in range(len(h))], heapq.nlargest(2, [4, 9, 1, 7]), heapq.nsmallest(2, [4, 9, 1, 7]))
hh = [9, 4, 7, 1]
heapq.heapify(hh)
print(hh[0])
import bisect

sl = [1, 3, 5, 7]
bisect.insort(sl, 4)
print(sl, bisect.bisect_left(sl, 5), bisect.bisect_right(sl, 5), bisect.bisect(sl, 0))
import operator

print(operator.add(2, 3), operator.itemgetter(1)([5, 6]), operator.attrgetter("real")(3), sorted([(1, "b"), (0, "a")], key=operator.itemgetter(1)))
import io

buf = io.StringIO()
buf.write("line one\n")
print("line two", file=buf)
print(repr(buf.getvalue()), io.StringIO("a\nb\n").readlines())
import statistics

print(statistics.mean([1, 2, 3, 4]), statistics.median([3, 1, 2]), statistics.median([1, 2, 3, 4]), statistics.mode([1, 1, 2]), round(statistics.stdev([2, 4, 4, 4, 5, 5, 7, 9]), 6))
import textwrap

print(textwrap.wrap("The quick brown fox jumps over the lazy dog", 15), repr(textwrap.dedent("    a\n      b\n")))
from typing import List, Dict, Optional


def typed(xs: List[int], d: Dict[str, int], o: Optional[str] = None) -> int:
    return sum(xs) + len(d)


print(typed([1, 2], {"a": 1}))
import fnmatch

print(fnmatch.fnmatch("data.csv", "*.csv"), fnmatch.fnmatch("x.py", "*.csv"), fnmatch.filter(["a.py", "b.c", "c.py"], "*.py"))
