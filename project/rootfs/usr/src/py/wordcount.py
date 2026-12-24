#!/bin/python
"""wordcount: lines, words and characters of files, and the words used most.

    python wordcount.py file...       or       command | python wordcount.py
"""
import sys
from collections import Counter


def count(text):
    words = [w.strip(".,;:!?()[]{}\"'").lower() for w in text.split()]
    words = [w for w in words if w]
    return text.count("\n"), len(words), len(text), Counter(words)


def main(paths):
    total = Counter()
    sources = paths or ["-"]
    for path in sources:
        if path == "-":
            text = sys.stdin.read()
        else:
            try:
                with open(path) as f:
                    text = f.read()
            except OSError as e:
                print(f"wordcount: {path}: {e.strerror}", file=sys.stderr)
                continue
        lines, words, chars, freq = count(text)
        total.update(freq)
        print(f"{lines:8} {words:8} {chars:8} {path if path != '-' else ''}")
    print()
    print("most used:")
    for word, n in total.most_common(10):
        print(f"  {word:20} {n}")


if __name__ == "__main__":
    main(sys.argv[1:])
