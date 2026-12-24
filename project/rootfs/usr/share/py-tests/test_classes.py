# Classes: inheritance, super, dunders, properties, class and static methods.
class Animal:
    kind = "animal"
    count = 0

    def __init__(self, name):
        self.name = name
        Animal.count += 1

    def speak(self):
        return f"{self.name} makes a sound"

    def __repr__(self):
        return f"{type(self).__name__}({self.name!r})"

    def __str__(self):
        return self.name


class Dog(Animal):
    kind = "dog"

    def __init__(self, name, breed):
        super().__init__(name)
        self.breed = breed

    def speak(self):
        return super().speak().replace("a sound", "woof")


class Puppy(Dog):
    def speak(self):
        return "small " + super().speak()


a, d, p = Animal("generic"), Dog("rex", "lab"), Puppy("bit", "pug")
print(a.speak(), d.speak(), p.speak(), sep=" | ")
print(repr(a), str(d), [p], d.breed, Dog.kind, Animal.kind, p.kind, Animal.count)
print(isinstance(p, Dog), isinstance(p, Animal), isinstance(a, Dog), issubclass(Puppy, Animal), issubclass(Dog, Puppy))
print(type(p).__name__, Puppy.__mro__, Puppy.__bases__, Dog.__name__, Dog.__qualname__)
print(hasattr(d, "breed"), getattr(d, "missing", "default"), d.__dict__)
setattr(d, "age", 3)
print(d.age, vars(d))
del d.age
print(hasattr(d, "age"))


class Vector:
    def __init__(self, x, y):
        self.x, self.y = x, y

    def __repr__(self):
        return f"Vector({self.x}, {self.y})"

    def __add__(self, o):
        return Vector(self.x + o.x, self.y + o.y)

    def __sub__(self, o):
        return Vector(self.x - o.x, self.y - o.y)

    def __mul__(self, k):
        return Vector(self.x * k, self.y * k)

    def __rmul__(self, k):
        return self * k

    def __neg__(self):
        return Vector(-self.x, -self.y)

    def __abs__(self):
        return (self.x ** 2 + self.y ** 2) ** 0.5

    def __eq__(self, o):
        return isinstance(o, Vector) and (self.x, self.y) == (o.x, o.y)

    def __hash__(self):
        return hash((self.x, self.y))

    def __lt__(self, o):
        return abs(self) < abs(o)

    def __bool__(self):
        return bool(self.x or self.y)

    def __iter__(self):
        yield self.x
        yield self.y

    def __getitem__(self, i):
        return (self.x, self.y)[i]

    def __len__(self):
        return 2


v, w = Vector(1, 2), Vector(3, 4)
print(v + w, w - v, v * 3, 2 * v, -v, abs(w), v == Vector(1, 2), v != w, v < w, sorted([w, v]))
print(bool(Vector(0, 0)), bool(v), list(v), v[1], len(v), {v: "a"}[Vector(1, 2)], tuple(w), max(v, w))
x, y = w
print(x, y, [c * 2 for c in v], Vector(1, 1) in [Vector(1, 1)])
v += w
print(v)


class Temperature:
    def __init__(self, c):
        self._c = c

    @property
    def celsius(self):
        return self._c

    @celsius.setter
    def celsius(self, value):
        if value < -273.15:
            raise ValueError("too cold")
        self._c = value

    @property
    def fahrenheit(self):
        return self._c * 9 / 5 + 32

    @staticmethod
    def describe():
        return "a temperature"

    @classmethod
    def boiling(cls):
        return cls(100)


t = Temperature(25)
print(t.celsius, t.fahrenheit, Temperature.describe(), t.describe(), Temperature.boiling().celsius)
t.celsius = 30
print(t.celsius)
try:
    t.celsius = -300
except ValueError as e:
    print("ValueError", e)
try:
    t.fahrenheit = 1
except AttributeError as e:
    print("AttributeError")


class Counter:
    def __init__(self):
        self.n = 0

    def __call__(self, step=1):
        self.n += step
        return self.n

    def __enter__(self):
        print("enter")
        return self

    def __exit__(self, et, ev, tb):
        print("exit", et.__name__ if et else None)
        return et is KeyError


ctr = Counter()
print(ctr(), ctr(5), callable(ctr))
with ctr as c:
    print("inside", c.n)
with Counter():
    raise KeyError("suppressed")
print("after with")
try:
    with Counter():
        raise ValueError("not suppressed")
except ValueError as e:
    print("propagated", e)


class Countdown:
    def __init__(self, n):
        self.n = n

    def __iter__(self):
        return self

    def __next__(self):
        if self.n <= 0:
            raise StopIteration
        self.n -= 1
        return self.n + 1


print(list(Countdown(5)), sum(Countdown(4)), [i for i in Countdown(3)])


class Base1:
    def who(self):
        return "Base1"


class Base2:
    def who(self):
        return "Base2"

    def only2(self):
        return "only2"


class Multi(Base1, Base2):
    pass


class Left(Base1):
    def who(self):
        return "Left>" + super().who()


class Right(Base1):
    def who(self):
        return "Right>" + super().who()


class Diamond(Left, Right):
    def who(self):
        return "Diamond>" + super().who()


print(Multi().who(), Multi().only2(), Diamond().who(), [k.__name__ for k in Diamond.__mro__])


class Stack(list):
    def push(self, x):
        self.append(x)

    def peek(self):
        return self[-1]


s = Stack()
s.push(1)
s.push(2)
s.extend([3, 4])
print(s, len(s), s.peek(), s.pop(), s, isinstance(s, list), sum(s), s[0], s[1:])


class DefaultDict(dict):
    def __missing__(self, key):
        self[key] = len(key)
        return self[key]


dd = DefaultDict(a=1)
print(dd["a"], dd["hello"], dd, len(dd), "hello" in dd)


class Shape:
    sides = 0

    def __init_subclass__(cls, **kwargs):
        super().__init_subclass__(**kwargs)
        cls.registered = True

    def area(self):
        raise NotImplementedError


class Square(Shape):
    sides = 4

    def __init__(self, s):
        self.s = s

    def area(self):
        return self.s ** 2


print(Square(3).area(), Square.sides, Square.registered, Shape.sides)
try:
    Shape().area()
except NotImplementedError:
    print("NotImplementedError")


class Slotted:
    __slots__ = ("a",)

    def __init__(self):
        self.a = 1


print(Slotted().a)


class Point:
    def __init__(self, x, y):
        self.x = x
        self.y = y

    def __eq__(self, other):
        return (self.x, self.y) == (other.x, other.y)

    def __repr__(self):
        return f"Point({self.x}, {self.y})"


try:
    hash(Point(1, 2))
except TypeError as e:
    print("TypeError:", e)
print(Point(1, 2) == Point(1, 2), Point(1, 2) != Point(2, 1))


class WithClassAttr:
    items = []

    def add(self, x):
        self.items.append(x)


w1, w2 = WithClassAttr(), WithClassAttr()
w1.add(1)
w2.add(2)
print(WithClassAttr.items, w1.items is w2.items)


class Meta(type):
    def __new__(mcs, name, bases, ns):
        ns["made_by"] = "Meta"
        return super().__new__(mcs, name, bases, ns)


class UsesMeta(metaclass=Meta):
    pass


print(UsesMeta.made_by, type(UsesMeta).__name__, isinstance(UsesMeta, type))
Dynamic = type("Dynamic", (object,), {"value": 42, "get": lambda self: self.value})
print(Dynamic().get(), Dynamic.__name__)


class Ordered:
    def __init__(self, v):
        self.v = v

    def __lt__(self, o):
        return self.v < o.v

    def __le__(self, o):
        return self.v <= o.v

    def __gt__(self, o):
        return self.v > o.v

    def __repr__(self):
        return f"O{self.v}"


print(sorted([Ordered(3), Ordered(1), Ordered(2)]), Ordered(1) < Ordered(2), Ordered(2) > Ordered(1), max([Ordered(5), Ordered(9)]))
print(str(object())[:8], object.__name__, type(type).__name__, type(None).__name__)


class GetAttr:
    def __getattr__(self, name):
        return name.upper()


print(GetAttr().hello, GetAttr().x)


class Desc:
    def __get__(self, obj, objtype=None):
        return "got" if obj is not None else "class"

    def __set_name__(self, owner, name):
        self.name = name


class HasDesc:
    attr = Desc()


print(HasDesc().attr, HasDesc.attr, HasDesc.__dict__["attr"].name)
print(Animal("z").__class__.__name__, a.__class__ is Animal, d.__class__.__bases__[0].__name__)
