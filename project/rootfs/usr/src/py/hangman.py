#!/bin/python
"""hangman: guess the word a letter at a time, keys as they are pressed.

Drawn with the terminal's escapes, keys from nyrf.getkey(); Esc quits.
"""
import random

try:
    import nyrf
except ImportError:
    nyrf = None

WORDS = """python kernel compiler terminal desktop network process scheduler
interpreter keyboard graphics bytecode iterator generator dictionary
exception function variable algorithm recursion""".split()

GALLOWS = [
    ["      ", "      ", "      ", "      "],
    ["  O   ", "      ", "      ", "      "],
    ["  O   ", "  |   ", "      ", "      "],
    ["  O   ", " /|   ", "      ", "      "],
    ["  O   ", " /|\\  ", "      ", "      "],
    ["  O   ", " /|\\  ", " /    ", "      "],
    ["  O   ", " /|\\  ", " / \\  ", "      "],
]


def key():
    if nyrf is not None:
        k = nyrf.getkey()
        return chr(k) if k < 0x100 else ""
    line = input("letter> ")
    return line[:1] or "\x1b"


def draw(word, guessed, misses, message):
    print("\x1b[2J\x1b[H", end="")
    print("\x1b[1m  hangman\x1b[0m   (letters guess, Esc quits)\n")
    print("   +---+")
    for i, row in enumerate(GALLOWS[len(misses)]):
        print("   |" + row)
    print("  =====\n")
    shown = " ".join(c if c in guessed else "_" for c in word)
    print("  word:   \x1b[1;36m" + shown + "\x1b[0m")
    print("  missed: \x1b[31m" + " ".join(sorted(misses)) + "\x1b[0m\n")
    print("  " + message, flush=True)


def play():
    word = random.choice(WORDS)
    guessed, misses = set(), set()
    message = "Guess a letter."
    while True:
        draw(word, guessed, misses, message)
        if all(c in guessed for c in word):
            print("  \x1b[32mYou got it!\x1b[0m")
            return True
        if len(misses) >= len(GALLOWS) - 1:
            print(f"  \x1b[31mHanged. The word was {word}.\x1b[0m")
            return False
        k = key().lower()
        if k == "\x1b":
            print("  Bye.")
            return None
        if not k.isalpha() or len(k) != 1:
            message = "Letters only."
        elif k in guessed or k in misses:
            message = f"'{k}' again?"
        elif k in word:
            guessed.add(k)
            message = f"Yes, '{k}' is there."
        else:
            misses.add(k)
            message = f"No '{k}'."


if __name__ == "__main__":
    random.seed()
    while play() is not None:
        print("\n  Again? (y/n)")
        if key().lower() != "y":
            break
