"""Tracebacks as text: format_exc, print_exc and friends, after CPython's
traceback. An exception's __traceback__ here is a list of (code, line)
pairs, innermost first, which is what the interpreter keeps."""
import sys


def _line(filename, lineno):
    try:
        with open(filename) as f:
            for i, text in enumerate(f, 1):
                if i == lineno:
                    return text.strip()
    except (OSError, UnicodeError):
        pass
    return ""


def format_tb(tb, limit=None):
    out = []
    entries = list(reversed(tb or []))
    if limit is not None:
        entries = entries[-limit:] if limit >= 0 else entries[:-limit]
    for code, lineno in entries:
        out.append(f'  File "{code.co_filename}", line {lineno}, in {code.co_name}\n')
        text = _line(code.co_filename, lineno)
        if text:
            out.append(f"    {text}\n")
    return out


def format_exception_only(exc, value=None):
    if value is None and isinstance(exc, BaseException):
        value = exc
    typ = type(value)
    name = typ.__qualname__
    if typ.__module__ not in ("builtins", "__main__"):
        name = typ.__module__ + "." + name
    msg = str(value)
    return [f"{name}: {msg}\n" if msg else f"{name}\n"]


def format_exception(exc, value=None, tb=None, limit=None, chain=True):
    if isinstance(exc, BaseException):
        value = exc
    out = []
    if chain and value is not None:
        if value.__cause__ is not None:
            out += format_exception(value.__cause__)
            out.append("\nThe above exception was the direct cause of the following exception:\n\n")
        elif value.__context__ is not None and not value.__suppress_context__:
            out += format_exception(value.__context__)
            out.append("\nDuring handling of the above exception, another exception occurred:\n\n")
    tb = value.__traceback__ if tb is None else tb
    if tb:
        out.append("Traceback (most recent call last):\n")
        out += format_tb(tb, limit)
    out += format_exception_only(value)
    return out


def format_exc(limit=None, chain=True):
    e = sys.exception()
    if e is None:
        return "NoneType: None\n"
    return "".join(format_exception(e, limit=limit, chain=chain))


def print_exc(limit=None, file=None, chain=True):
    print(format_exc(limit, chain), end="", file=sys.stderr if file is None else file)


def print_exception(exc, value=None, tb=None, limit=None, file=None, chain=True):
    print("".join(format_exception(exc, value, tb, limit, chain)), end="", file=sys.stderr if file is None else file)


def format_stack(limit=None):
    return []


def print_stack(limit=None, file=None):
    pass
