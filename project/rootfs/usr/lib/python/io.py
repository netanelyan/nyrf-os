"""In-memory streams: StringIO and BytesIO, after CPython's io."""

SEEK_SET, SEEK_CUR, SEEK_END = 0, 1, 2
DEFAULT_BUFFER_SIZE = 8192
open = open
TextIOWrapper = type(open.__self__) if hasattr(open, "__self__") else object


class UnsupportedOperation(OSError, ValueError):
    pass


class _Memory:
    def __init__(self, initial, empty):
        self._buf = initial if initial is not None else empty
        self._empty = empty
        self._pos = 0
        self.closed = False

    def _check(self):
        if self.closed:
            raise ValueError("I/O operation on closed file.")

    def write(self, s):
        self._check()
        if not isinstance(s, type(self._empty)):
            raise TypeError(f"{'string' if isinstance(self._empty, str) else 'a bytes-like object'} argument expected, got '{type(s).__name__}'")
        if self._pos == len(self._buf):
            self._buf += s
        else:
            self._buf = self._buf[: self._pos] + s + self._buf[self._pos + len(s):]
        self._pos += len(s)
        return len(s)

    def writelines(self, lines):
        for line in lines:
            self.write(line)

    def read(self, n=-1):
        self._check()
        if n is None or n < 0:
            n = len(self._buf) - self._pos
        out = self._buf[self._pos: self._pos + n]
        self._pos += len(out)
        return out

    def readline(self, limit=-1):
        self._check()
        nl = "\n" if isinstance(self._empty, str) else b"\n"
        end = self._buf.find(nl, self._pos)
        end = len(self._buf) if end < 0 else end + 1
        if limit is not None and limit >= 0:
            end = min(end, self._pos + limit)
        out = self._buf[self._pos: end]
        self._pos = end
        return out

    def readlines(self, hint=-1):
        lines = []
        while True:
            line = self.readline()
            if not line:
                return lines
            lines.append(line)

    def seek(self, pos, whence=0):
        self._check()
        if whence == 0:
            self._pos = pos
        elif whence == 1:
            self._pos += pos
        else:
            self._pos = len(self._buf) + pos
        self._pos = max(0, self._pos)
        return self._pos

    def tell(self):
        return self._pos

    def truncate(self, size=None):
        if size is None:
            size = self._pos
        self._buf = self._buf[:size]
        return size

    def getvalue(self):
        self._check()
        return self._buf

    def flush(self):
        pass

    def close(self):
        self.closed = True

    def readable(self):
        return True

    def writable(self):
        return True

    def seekable(self):
        return True

    def isatty(self):
        return False

    def __iter__(self):
        return self

    def __next__(self):
        line = self.readline()
        if not line:
            raise StopIteration
        return line

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()
        return False


class StringIO(_Memory):
    def __init__(self, initial_value="", newline="\n"):
        super().__init__(initial_value or "", "")


class BytesIO(_Memory):
    def __init__(self, initial_bytes=b""):
        super().__init__(bytes(initial_bytes), b"")

    def getbuffer(self):
        return self._buf
