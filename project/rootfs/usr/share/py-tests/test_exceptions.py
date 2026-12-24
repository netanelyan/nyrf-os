# Exceptions: handlers, finally, chaining, the built-in hierarchy and messages.
def attempt(fn):
    try:
        fn()
    except Exception as e:
        return f"{type(e).__name__}: {e}"
    return "no error"


cases = [
    lambda: 1 / 0,
    lambda: [][1],
    lambda: {}["k"],
    lambda: int("x"),
    lambda: undefined_name,
    lambda: None.attr,
    lambda: "a" + 1,
    lambda: 1 + "a",
    lambda: len(5),
    lambda: [1, 2].index(9),
    lambda: "abc".index("z"),
    lambda: {1}.remove(2),
    lambda: [].pop(),
    lambda: iter(3),
    lambda: next(iter([])),
    lambda: float("abc"),
    lambda: int("12", 2),
    lambda: chr(-1),
    lambda: ord("ab"),
    lambda: "%d" % "s",
    lambda: "{}".format(),
    lambda: max([]),
    lambda: sorted([1, "a"]),
    lambda: hash([]),
    lambda: (1, 2)[5],
    lambda: "s"[9],
    lambda: object().x,
    lambda: (1).__foo__,
    lambda: [1] * "a",
    lambda: abs("a"),
    lambda: -"a",
    lambda: 10 ** 5000 + 0.0,
    lambda: range(1.5),
    lambda: [1][1.5],
    lambda: (lambda a, b: 0)(1),
    lambda: (lambda a: 0)(1, 2),
    lambda: (lambda: 0)(x=1),
    lambda: dict(a=1)["b"],
    lambda: int(None),
    lambda: list(5),
    lambda: 1 < "a",
    lambda: {}.popitem(),
    lambda: bytes([300]),
    lambda: "x" * 2.0,
    lambda: [1, 2, 3][::0],
    lambda: 0 ** -1,
    lambda: divmod(1, 0),
    lambda: 5 % 0,
    lambda: int("9" * 5000),
]
for fn in cases:
    print(attempt(fn))

try:
    raise ValueError("bad value")
except (TypeError, ValueError) as e:
    print("caught", type(e).__name__, e.args)
else:
    print("no else")
finally:
    print("finally runs")

try:
    pass
except Exception:
    print("no")
else:
    print("else runs")
finally:
    print("finally too")


def returns_in_finally():
    try:
        return "try"
    finally:
        print("finally before return")


def finally_overrides():
    try:
        return 1
    finally:
        return 2


def except_return():
    try:
        raise KeyError
    except KeyError:
        return "from except"
    finally:
        print("cleanup after except")


print(returns_in_finally(), finally_overrides(), except_return())


class AppError(Exception):
    pass


class DatabaseError(AppError):
    def __init__(self, table, code):
        super().__init__(f"table {table} failed with {code}")
        self.table = table
        self.code = code


try:
    raise DatabaseError("users", 42)
except AppError as e:
    print(type(e).__name__, e, e.table, e.code, isinstance(e, Exception), e.args)

try:
    try:
        1 / 0
    except ZeroDivisionError as e:
        raise RuntimeError("wrapped") from e
except RuntimeError as e:
    print(e, type(e.__cause__).__name__, e.__suppress_context__)

try:
    try:
        {}["x"]
    except KeyError:
        raise ValueError("during handling")
except ValueError as e:
    print(e, type(e.__context__).__name__, e.__cause__)

try:
    try:
        raise OSError("inner")
    except OSError:
        raise TypeError("no context") from None
except TypeError as e:
    print(e, e.__cause__, e.__suppress_context__)


def reraiser():
    try:
        raise LookupError("original")
    except LookupError:
        print("handling, then re-raise")
        raise


try:
    reraiser()
except LookupError as e:
    print("re-raised", e)

for exc in (IndexError, KeyError, ZeroDivisionError, FileNotFoundError, RecursionError, UnboundLocalError):
    print(exc.__name__, [b.__name__ for b in exc.__mro__[1:]])

print(issubclass(KeyError, LookupError), issubclass(FileNotFoundError, OSError), issubclass(bool, int))
try:
    assert 1 + 1 == 3, "math is broken"
except AssertionError as e:
    print("AssertionError", e)
try:
    assert False
except AssertionError as e:
    print("bare assert", repr(e))

e = ValueError("a", 1)
print(e.args, str(e), repr(e), repr(KeyError("k")), str(KeyError("k")), str(Exception()), repr(Exception()))
try:
    raise SystemExit(3)
except SystemExit as se:
    print("SystemExit", se.code)
try:
    raise StopIteration(7)
except StopIteration as si:
    print("StopIteration", si.value)
try:
    open("/no/such/file.txt")
except FileNotFoundError as fe:
    print(fe.errno, fe.strerror, fe.filename, fe)
except OSError as oe:
    print("other OSError", oe)


def nested_finally():
    out = []
    for i in range(3):
        try:
            if i == 1:
                continue
            out.append(i)
        finally:
            out.append(f"f{i}")
    return out


print(nested_finally())


def break_in_try():
    for i in range(5):
        try:
            if i == 2:
                break
        finally:
            print("finally", i)
    return i


print(break_in_try())


def gen_error():
    yield 1
    raise ValueError("from generator")


try:
    for v in gen_error():
        print("value", v)
except ValueError as e:
    print("caught", e)


def unbound():
    print(x)
    x = 1


try:
    unbound()
except UnboundLocalError as e:
    print("UnboundLocalError:", e)
try:
    raise TypeError
except TypeError as e:
    print(repr(e), e.args)
try:
    raise ValueError
except ValueError as e:
    print("class raised", type(e).__name__)
try:
    raise 5
except TypeError as e:
    print("TypeError:", e)
print(isinstance(ValueError(), BaseException), ValueError.__base__.__name__, BaseException.__subclasses__ is not None)
try:
    exec("x = (1,")
except SyntaxError as e:
    print("SyntaxError", e.msg, e.lineno)
try:
    exec("def f(:\n  pass")
except SyntaxError as e:
    print("SyntaxError", e.lineno)
try:
    eval("1 +")
except SyntaxError as e:
    print("SyntaxError", e.msg)
results = []
for value in ["1", "x", "2", None]:
    try:
        results.append(int(value))
    except ValueError:
        results.append("bad")
    except TypeError:
        results.append("none")
print(results)
try:
    try:
        raise KeyError(1)
    finally:
        print("inner finally")
except KeyError as e:
    print("outer caught", e)
err = None
try:
    1 / 0
except ZeroDivisionError as err2:
    err = err2
print(type(err).__name__, "err2" in dir())
