"""@dataclass: __init__, __repr__, __eq__ (and ordering, frozen) from a
class's annotated fields, after CPython's dataclasses."""

__all__ = ["dataclass", "field", "fields", "asdict", "astuple", "replace", "is_dataclass", "FrozenInstanceError", "MISSING"]


class _Missing:
    def __repr__(self):
        return "MISSING"


MISSING = _Missing()


class FrozenInstanceError(AttributeError):
    pass


class Field:
    def __init__(self, default=MISSING, default_factory=MISSING, init=True, repr=True, compare=True, hash=None,
                 kw_only=False):
        self.name = None
        self.type = None
        self.default = default
        self.default_factory = default_factory
        self.init = init
        self.repr = repr
        self.compare = compare
        self.hash = hash
        self.kw_only = kw_only

    def __repr__(self):
        return f"Field(name={self.name!r},default={self.default!r})"


def field(*, default=MISSING, default_factory=MISSING, init=True, repr=True, compare=True, hash=None, kw_only=False):
    if default is not MISSING and default_factory is not MISSING:
        raise ValueError("cannot specify both default and default_factory")
    return Field(default, default_factory, init, repr, compare, hash, kw_only)


def fields(obj):
    flds = getattr(obj, "__dataclass_fields__", None)
    if flds is None:
        raise TypeError("must be called with a dataclass type or instance")
    return tuple(flds.values())


def is_dataclass(obj):
    return hasattr(obj, "__dataclass_fields__")


def _process(cls, init, repr_, eq, order, frozen, unsafe_hash):
    annotations = cls.__dict__.get("__annotations__", {})
    flds = {}
    for base in reversed(cls.__mro__[1:]):
        for f in getattr(base, "__dataclass_fields__", {}).values():
            flds[f.name] = f
    for name, typ in annotations.items():
        default = cls.__dict__.get(name, MISSING)
        if isinstance(default, Field):
            f = default
        else:
            f = Field(default=default)
        f.name = name
        f.type = typ
        if isinstance(f.default, (list, dict, set)):
            raise ValueError(f"mutable default {type(f.default)} for field {name} is not allowed: use default_factory")
        flds[name] = f
        if f.default is not MISSING:
            setattr(cls, name, f.default)
        elif name in cls.__dict__:
            delattr(cls, name)
    cls.__dataclass_fields__ = flds
    names = [f.name for f in flds.values()]

    if init:
        init_fields = [f for f in flds.values() if f.init]
        seen_default = False
        for f in init_fields:
            has_default = f.default is not MISSING or f.default_factory is not MISSING
            if not has_default and seen_default and not f.kw_only:
                raise TypeError(f"non-default argument {f.name!r} follows default argument")
            seen_default = seen_default or has_default

        def __init__(self, *args, **kwargs):
            positional = [f for f in init_fields if not f.kw_only]
            if len(args) > len(positional):
                raise TypeError(f"{cls.__name__}.__init__() takes {len(positional) + 1} positional arguments but {len(args) + 1} were given")
            values = {}
            for f, v in zip(positional, args):
                values[f.name] = v
            for k, v in kwargs.items():
                if k in values:
                    raise TypeError(f"{cls.__name__}.__init__() got multiple values for argument {k!r}")
                if k not in flds or not flds[k].init:
                    raise TypeError(f"{cls.__name__}.__init__() got an unexpected keyword argument {k!r}")
                values[k] = v
            for f in flds.values():
                if f.name in values:
                    value = values[f.name]
                elif f.default is not MISSING:
                    value = f.default
                elif f.default_factory is not MISSING:
                    value = f.default_factory()
                elif not f.init:
                    continue
                else:
                    raise TypeError(f"{cls.__name__}.__init__() missing 1 required positional argument: {f.name!r}")
                object.__setattr__(self, f.name, value)
            post = getattr(self, "__post_init__", None)
            if post is not None:
                post()

        cls.__init__ = __init__

    if repr_ and "__repr__" not in cls.__dict__:
        def __repr__(self):
            shown = ", ".join(f"{f.name}={getattr(self, f.name)!r}" for f in flds.values() if f.repr)
            return f"{type(self).__qualname__}({shown})"

        cls.__repr__ = __repr__

    def key(self):
        return tuple(getattr(self, f.name) for f in flds.values() if f.compare)

    if eq and "__eq__" not in cls.__dict__:
        def __eq__(self, other):
            if other.__class__ is self.__class__:
                return key(self) == key(other)
            return NotImplemented

        cls.__eq__ = __eq__
        if not unsafe_hash and not frozen:
            cls.__hash__ = None

    if order:
        def make(op):
            def compare(self, other):
                if other.__class__ is self.__class__:
                    return op(key(self), key(other))
                return NotImplemented
            return compare

        cls.__lt__ = make(lambda a, b: a < b)
        cls.__le__ = make(lambda a, b: a <= b)
        cls.__gt__ = make(lambda a, b: a > b)
        cls.__ge__ = make(lambda a, b: a >= b)

    if frozen or unsafe_hash:
        cls.__hash__ = lambda self: hash(key(self))

    if frozen:
        def __setattr__(self, name, value):
            raise FrozenInstanceError(f"cannot assign to field {name!r}")

        def __delattr__(self, name):
            raise FrozenInstanceError(f"cannot delete field {name!r}")

        cls.__setattr__ = __setattr__
        cls.__delattr__ = __delattr__

    cls.__match_args__ = tuple(f.name for f in flds.values() if f.init)
    return cls


def dataclass(cls=None, /, *, init=True, repr=True, eq=True, order=False, unsafe_hash=False, frozen=False,
              match_args=True, kw_only=False, slots=False):
    def wrap(c):
        return _process(c, init, repr, eq, order, frozen, unsafe_hash)

    if cls is None:
        return wrap
    return wrap(cls)


def asdict(obj):
    if is_dataclass(obj) and not isinstance(obj, type):
        return {f.name: asdict(getattr(obj, f.name)) for f in fields(obj)}
    if isinstance(obj, (list, tuple)):
        return type(obj)(asdict(v) for v in obj)
    if isinstance(obj, dict):
        return {asdict(k): asdict(v) for k, v in obj.items()}
    return obj


def astuple(obj):
    if is_dataclass(obj) and not isinstance(obj, type):
        return tuple(astuple(getattr(obj, f.name)) for f in fields(obj))
    if isinstance(obj, (list, tuple)):
        return type(obj)(astuple(v) for v in obj)
    return obj


def replace(obj, **changes):
    values = {f.name: getattr(obj, f.name) for f in fields(obj) if f.init}
    values.update(changes)
    return type(obj)(**values)
