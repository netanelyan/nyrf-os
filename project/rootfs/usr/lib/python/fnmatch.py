"""Shell-style wildcards: *, ?, [seq] and [!seq], after CPython's fnmatch."""


def fnmatchcase(name, pat):
    return _match(name, 0, pat, 0)


def fnmatch(name, pat):
    return fnmatchcase(name, pat)


def filter(names, pat):
    return [n for n in names if fnmatchcase(n, pat)]


def _match(s, i, p, j):
    while j < len(p):
        c = p[j]
        if c == "*":
            while j < len(p) and p[j] == "*":
                j += 1
            if j == len(p):
                return True
            for k in range(i, len(s) + 1):
                if _match(s, k, p, j):
                    return True
            return False
        if i >= len(s):
            return False
        if c == "?":
            i += 1
            j += 1
            continue
        if c == "[":
            end = p.find("]", j + 2)
            if end < 0:
                if s[i] != "[":
                    return False
                i += 1
                j += 1
                continue
            body = p[j + 1:end]
            neg = body.startswith("!")
            if neg:
                body = body[1:]
            ok = False
            k = 0
            while k < len(body):
                if k + 2 < len(body) and body[k + 1] == "-":
                    ok = ok or body[k] <= s[i] <= body[k + 2]
                    k += 3
                else:
                    ok = ok or s[i] == body[k]
                    k += 1
            if ok == neg:
                return False
            i += 1
            j = end + 1
            continue
        if s[i] != c:
            return False
        i += 1
        j += 1
    return i == len(s)
