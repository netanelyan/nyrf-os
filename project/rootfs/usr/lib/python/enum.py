"""Enumerations: Enum, IntEnum, Flag and auto, after CPython's enum - the
members made when the class is, each an instance with a name and a value."""

__all__ = ["Enum", "IntEnum", "Flag", "IntFlag", "auto", "unique", "StrEnum"]
Flag = None  # until it is defined below; the metaclass asks


class auto:
    _counter = 0

    def __init__(self):
        auto._counter += 1
        self._order = auto._counter
        self.value = None


class EnumMeta(type):
    def __new__(mcls, name, bases, ns, **kwargs):
        members = []
        for key, value in list(ns.items()):
            if key.startswith("_") or callable(value) and not isinstance(value, auto) or isinstance(value, (classmethod, staticmethod, property)):
                continue
            members.append((key, value))
        for key, _ in members:
            del ns[key]
        cls = super().__new__(mcls, name, bases, ns)
        cls._member_map_ = {}
        cls._value2member_map_ = {}
        cls._member_names_ = []
        is_flag = Flag is not None and any(issubclass(b, Flag) for b in bases if isinstance(b, EnumMeta))
        last = 0
        for key, value in members:
            if isinstance(value, auto):
                if is_flag:
                    value = 1 << (last.bit_length() if last else 0) if last else 1
                else:
                    value = cls._generate_next_value_(key, 1, len(cls._member_names_), [m._value_ for m in cls._member_map_.values()])
            if value in cls._value2member_map_:
                cls._member_map_[key] = cls._value2member_map_[value]
                continue
            base = next((b for b in cls.__mro__[1:] if b in (int, str)), None)
            if base is not None:
                member = base.__new__(cls, value)
            else:
                member = object.__new__(cls)
            member._name_ = key
            member._value_ = value
            cls._member_map_[key] = member
            cls._value2member_map_[value] = member
            cls._member_names_.append(key)
            type.__setattr__(cls, key, member)
            if isinstance(value, int):
                last = value
        return cls

    def __iter__(cls):
        return iter([cls._member_map_[n] for n in cls._member_names_])

    def __reversed__(cls):
        return iter([cls._member_map_[n] for n in reversed(cls._member_names_)])

    def __len__(cls):
        return len(cls._member_names_)

    def __contains__(cls, member):
        if isinstance(member, cls):
            return True
        return member in cls._value2member_map_

    def __getitem__(cls, name):
        return cls._member_map_[name]

    def __call__(cls, value, *args, **kwargs):
        if isinstance(value, cls):
            return value
        try:
            return cls._value2member_map_[value]
        except (KeyError, TypeError):
            pass
        if issubclass(cls, Flag) and isinstance(value, int):
            return cls._make_flag(value)
        raise ValueError(f"{value!r} is not a valid {cls.__qualname__}")

    @property
    def __members__(cls):
        return dict(cls._member_map_)

    def __repr__(cls):
        return f"<enum {cls.__name__!r}>"


class Enum(metaclass=EnumMeta):
    @staticmethod
    def _generate_next_value_(name, start, count, last_values):
        for v in reversed(last_values):
            if isinstance(v, int):
                return v + 1
        return start

    @property
    def name(self):
        return self._name_

    @property
    def value(self):
        return self._value_

    def __repr__(self):
        return f"<{type(self).__name__}.{self._name_}: {self._value_!r}>"

    def __str__(self):
        return f"{type(self).__name__}.{self._name_}"

    def __format__(self, spec):
        return format(str(self), spec)

    def __hash__(self):
        return hash(self._name_)

    def __eq__(self, other):
        return self is other

    def __reduce_ex__(self, proto):
        return self.__class__, (self._value_,)


class IntEnum(int, Enum):
    def __str__(self):
        return str(self._value_)

    def __format__(self, spec):
        return format(self._value_, spec)

    def __eq__(self, other):
        if isinstance(other, Enum):
            return self is other
        return self._value_ == other

    def __hash__(self):
        return hash(self._value_)

    def __lt__(self, other):
        return self._value_ < int(other)

    def __gt__(self, other):
        return self._value_ > int(other)

    def __le__(self, other):
        return self._value_ <= int(other)

    def __ge__(self, other):
        return self._value_ >= int(other)

    def __int__(self):
        return self._value_

    def __index__(self):
        return self._value_


class StrEnum(str, Enum):
    @staticmethod
    def _generate_next_value_(name, start, count, last_values):
        return name.lower()

    def __str__(self):
        return self._value_

    def __eq__(self, other):
        if isinstance(other, Enum):
            return self is other
        return self._value_ == other

    def __hash__(self):
        return hash(self._value_)


class Flag(Enum):
    @classmethod
    def _make_flag(cls, value):
        names = [m._name_ for m in cls if m._value_ & value == m._value_ and m._value_]
        member = object.__new__(cls)
        member._name_ = "|".join(names) if names else None
        member._value_ = value
        return member

    def __or__(self, other):
        return type(self)(self._value_ | other._value_)

    def __and__(self, other):
        return type(self)(self._value_ & other._value_)

    def __xor__(self, other):
        return type(self)(self._value_ ^ other._value_)

    def __contains__(self, other):
        return other._value_ & self._value_ == other._value_

    def __bool__(self):
        return bool(self._value_)

    def __eq__(self, other):
        return isinstance(other, Flag) and self._value_ == other._value_

    def __hash__(self):
        return hash(self._value_)

    def __iter__(self):
        return iter([m for m in type(self) if m._value_ and m._value_ & self._value_ == m._value_])


class IntFlag(int, Flag):
    def __str__(self):
        return str(self._value_)


def unique(enumeration):
    seen = {}
    for name, member in enumeration.__members__.items():
        if name != member.name:
            raise ValueError(f"duplicate values found in {enumeration!r}: {name} -> {member.name}")
    return enumeration
