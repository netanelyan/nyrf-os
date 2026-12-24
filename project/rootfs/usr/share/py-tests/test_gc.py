# The collector: garbage made in loops, cycles, deep structures, and
# objects that must survive while it runs.
import gc


class Node:
    def __init__(self, value, next=None):
        self.value = value
        self.next = next


keep = None
for round_ in range(20):
    head = None
    for i in range(5000):
        head = Node(i, head)
    a, b = Node("a"), Node("b")
    a.next, b.next = b, a  # a cycle, garbage at the end of the round
    total = 0
    n = head
    while n is not None:
        total += n.value
        n = n.next
    if round_ == 7:
        keep = head
print(total, keep.value, sum(1 for _ in iter(lambda it=[keep]: it.__setitem__(0, it[0].next) or it[0], None)))
gc.collect()
n, count = keep, 0
while n is not None:
    count += 1
    n = n.next
print(count)
big = [[i, str(i), {"k": i}] for i in range(20000)]
gc.collect()
print(len(big), big[12345], sum(row[0] for row in big))
del big
strings = []
for i in range(3000):
    s = "x" * (i % 50) + str(i)
    strings.append(s.upper())
gc.collect()
print(len(strings), strings[-1], len("".join(strings)))
d = {}
for i in range(30000):
    d[i] = (i, [i] * 3)
    if i % 3 == 0:
        del d[i]
gc.collect()
print(len(d), d[29999], sum(v[0] for v in d.values()))
deep = []
cur = deep
for i in range(5000):
    nxt = [i]
    cur.append(nxt)
    cur = nxt
gc.collect()
depth, cur = 0, deep
while len(cur) > 1 or (cur and isinstance(cur[-1], list)):
    cur = cur[-1]
    depth += 1
print(depth)


def make_closures():
    out = []
    for i in range(1000):
        out.append(lambda i=i: i * 2)
    return out


fs = make_closures()
gc.collect()
print(sum(f() for f in fs))


def gen_with_state(n):
    data = list(range(n))
    for x in data:
        yield x * x


g = gen_with_state(10000)
first = [next(g) for _ in range(10)]
gc.collect()
print(first[-1], sum(g))
cyc = {}
cyc["self"] = cyc
lst = [1]
lst.append(lst)
del cyc, lst
gc.collect()
objs = [object() for _ in range(10000)]
ids = len(set(map(id, objs)))
print(ids)
text = ""
for i in range(2000):
    text += chr(65 + i % 26)
print(len(text), text[:30])
words = ("lorem ipsum dolor sit amet consectetur " * 500).split()
freq = {}
for w in words:
    freq[w] = freq.get(w, 0) + 1
gc.collect()
print(sorted(freq.items()))
