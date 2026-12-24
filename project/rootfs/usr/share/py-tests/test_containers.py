# Lists, tuples, dicts and sets, comprehensions, slicing, unpacking, sorting.
a = [3, 1, 4, 1, 5, 9, 2, 6]
print(a, len(a), a[0], a[-1], a[2:5], a[::3], a[::-1], a[-3:], a[1:-1:2])
a.append(5)
a.extend([3, 5])
a.insert(0, 0)
a.insert(-1, 7)
print(a, a.count(5), a.index(9), a.pop(), a.pop(0), a)
a.remove(1)
print(a, sorted(a), sorted(a, reverse=True), a)
a.sort()
print(a)
a.reverse()
print(a, 4 in a, 8 in a, 8 not in a, min(a), max(a), sum(a))
b = a.copy()
b[0] = 100
print(a[0], b[0], a == b, a != b, [1, 2] < [1, 3], [1, 2] < [1, 2, 0], [2] > [1, 9])
c = [0] * 5
c[1:3] = [7, 8, 9]
print(c)
c[::2] = ["x", "y", "z"]
print(c)
del c[1]
print(c)
del c[::2]
print(c)
c[:] = []
print(c, [] == [], [[]] * 2, [1, 2] * 2, [1] + [2, 3])
m = [[0] * 3 for _ in range(3)]
m[1][1] = 5
print(m, [row[1] for row in m], [[r[i] for r in m] for i in range(3)])
t = (1, 2, 3)
print(t, t[1], t[-1:], t + (4,), t * 2, len(t), t.count(2), t.index(3), (1,), (), tuple([1, 2]))
print((1, 2) < (1, 3), (1, 2) == (1, 2), hash((1, 2)) == hash((1, 2)), max((1, 9), (2, 0)))
x, y, z = t
print(x, y, z)
first, *rest = [1, 2, 3, 4]
*init, last = "abcd"
p, (q, r), s = 1, (2, 3), 4
h, *mid, tl = range(6)
print(first, rest, init, last, p, q, r, s, h, mid, tl)
a, b = b, a = 1, 2
print(a, b)
d = {"one": 1, "two": 2}
d["three"] = 3
print(d, d["two"], len(d), "one" in d, 1 in d, list(d), list(d.values()), list(d.items()))
print(d.get("four"), d.get("four", 4), d.setdefault("four", 44), d.pop("one"), d.pop("x", None), d)
d.update({"five": 5}, six=6)
d.update([("seven", 7)])
print(d, sorted(d), sorted(d.items(), key=lambda kv: kv[1]))
del d["two"]
print(d.popitem(), d, dict(a=1, b=2), dict([("k", "v")]), dict(zip("abc", range(3))), dict.fromkeys("xy", 0))
e = {}
for word in "the cat and the hat and the bat".split():
    e[word] = e.get(word, 0) + 1
print(e, max(e, key=e.get), {k: v for k, v in e.items() if v > 1})
print({1: "a", 2: "b"} == {2: "b", 1: "a"}, {1: 2} | {3: 4}, list(reversed({1: 0, 2: 0, 3: 0})))
nested = {"a": {"b": [1, 2, {"c": 3}]}}
print(nested["a"]["b"][2]["c"], nested)
st = {3, 1, 2}
st.add(4)
st.discard(10)
st.remove(1)
print(sorted(st), len(st), 2 in st, {1, 2} | {2, 3}, {1, 2} & {2, 3}, {1, 2} - {2, 3}, {1, 2} ^ {2, 3})
print({1, 2} <= {1, 2, 3}, {1, 2} < {1, 2}, {1, 2, 3} >= {3}, {1}.isdisjoint({2}), {1, 2}.issubset([1, 2, 3]))
print(set(), frozenset({1, 2}) == {1, 2}, {frozenset({1}): "fs"}, set("abc") == set("cab"), len({1, 1, 1}))
print({x * x for x in range(-3, 4)}, sorted({c for c in "mississippi"}))
print([x for x in range(20) if x % 3 == 0], [(i, j) for i in range(3) for j in range(i)], [y for x in [[1, 2], [3]] for y in x])
print(list(enumerate("abc")), list(enumerate("ab", start=1)), list(zip([1, 2, 3], "ab")), list(zip()))
print(list(map(str.upper, ["a", "b"])), list(map(lambda x, y: x + y, [1, 2], [10, 20])), list(filter(None, [0, 1, "", "a"])))
print(list(reversed([1, 2, 3])), list(reversed(range(4))), list(range(10, 0, -3)), list(range(0)), range(5)[2], range(0, 10, 2)[-1])
print(len(range(0, 100, 7)), 49 in range(0, 100, 7), range(3) == range(0, 3), list(range(5)[1:4]), range(1, 7, 2))
print(any([0, 0, 1]), all([1, 1, 0]), any([]), all([]), sorted([3, 1, 2], key=lambda v: -v))
people = [("ann", 30), ("bob", 25), ("cat", 30), ("dan", 25)]
print(sorted(people, key=lambda p: p[1]), sorted(people, key=lambda p: (-p[1], p[0])))
print(sorted([("b", 1), ("a", 1), ("c", 0)], key=lambda t: t[1]), min(people, key=lambda p: p[1]))
g = (i * 2 for i in range(5))
print(next(g), next(g), list(g), sum(i for i in range(10)), max(len(w) for w in ["a", "abc"]))
print(list(zip(*[[1, 2, 3], [4, 5, 6]])), [list(p) for p in zip("ab", "cd")])
grid = [[1, 2], [3, 4]]
flat = [v for row in grid for v in row]
print(flat, sum(flat), [sum(row) for row in grid], list(map(list, zip(*grid))))
lst = [5, 3, 8]
lst += [1]
lst *= 2
print(lst, lst[lst.index(8)], sorted(set(lst)))
counts = {}
for ch in "abracadabra":
    counts[ch] = counts.get(ch, 0) + 1
print(sorted(counts.items(), key=lambda kv: (-kv[1], kv[0])))
stack = []
for i in range(3):
    stack.append(i)
print(stack.pop(), stack.pop(), stack)
q = [1, 2, 3]
print(q.pop(0), q, q.clear(), q)
print([1, 2, 3][::-1][0], "".join(sorted("dcba")), sorted(["B", "a", "C"], key=str.lower))
mat = [[1, 2, 3], [4, 5, 6], [7, 8, 9]]
print([mat[i][i] for i in range(3)], [r[::-1] for r in mat][::-1])
print(dict(sorted({"b": 2, "a": 1}.items())), {k: v for k, v in zip("ab", [1, 2])})
print(list({"x": 1, "y": 2}.keys() & {"y", "z"}), sorted({"a": 1, "b": 2}.keys() | {"c"}))
print([1, [2, [3, [4]]]], str([1, (2, {3: "4"})]))
r = []
r.append(r)
print(r, len(r[0]))
dd = {}
dd["self"] = dd
print(dd)
