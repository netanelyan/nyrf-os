"""warnings.warn: a line on stderr, each place once, after CPython's warnings."""
import sys

_seen = set()
_filters = []


def warn(message, category=None, stacklevel=1, source=None):
    if isinstance(message, Warning):
        category = type(message)
    if category is None:
        category = UserWarning
    for action, cat in _filters:
        if issubclass(category, cat):
            if action == "ignore":
                return
            if action == "error":
                raise category(message)
    key = (str(message), category)
    if key in _seen:
        return
    _seen.add(key)
    print(f"{category.__name__}: {message}", file=sys.stderr)


def simplefilter(action, category=Warning, lineno=0, append=False):
    _filters.insert(0, (action, category))


def filterwarnings(action, message="", category=Warning, module="", lineno=0, append=False):
    _filters.insert(0, (action, category))


def resetwarnings():
    _filters.clear()


class catch_warnings:
    def __init__(self, record=False):
        self.record = record

    def __enter__(self):
        self._saved = list(_filters)
        return [] if self.record else None

    def __exit__(self, *exc):
        _filters[:] = self._saved
        return False
