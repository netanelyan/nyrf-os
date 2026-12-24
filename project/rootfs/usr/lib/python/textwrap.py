"""Text wrapping and filling, after CPython's textwrap."""


def wrap(text, width=70, initial_indent="", subsequent_indent="", break_long_words=True, **kwargs):
    words = text.split()
    lines = []
    line = initial_indent
    empty = True
    for word in words:
        indent = initial_indent if not lines else subsequent_indent
        candidate = word if empty else line + " " + word
        if empty:
            candidate = indent + word
        if len(candidate) <= width or empty:
            while break_long_words and len(candidate) > width and empty:
                lines.append(candidate[:width])
                candidate = subsequent_indent + candidate[width:]
            line = candidate
            empty = False
        else:
            lines.append(line)
            line = subsequent_indent + word
            while break_long_words and len(line) > width:
                lines.append(line[:width])
                line = subsequent_indent + line[width:]
    if not empty:
        lines.append(line)
    return lines


def fill(text, width=70, **kwargs):
    return "\n".join(wrap(text, width, **kwargs))


def shorten(text, width, placeholder=" [...]", **kwargs):
    text = " ".join(text.split())
    if len(text) <= width:
        return text
    words = text.split()
    out = ""
    for w in words:
        candidate = (out + " " + w).strip()
        if len(candidate) + len(placeholder) > width:
            break
        out = candidate
    return out + placeholder


def dedent(text):
    lines = text.split("\n")
    margins = [len(l) - len(l.lstrip()) for l in lines if l.strip()]
    margin = min(margins) if margins else 0
    return "\n".join(l[margin:] if l.strip() else l.strip(" \t") for l in lines)


def indent(text, prefix, predicate=None):
    if predicate is None:
        predicate = lambda line: line.strip()
    return "".join(prefix + line if predicate(line) else line for line in text.splitlines(True))
