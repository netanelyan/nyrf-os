#!/bin/python
"""primes: the sieve of Eratosthenes, and how long it took.

    python primes.py [limit]          (a million by default)
"""
import sys
import time


def sieve(n):
    is_prime = bytearray([1]) * (n + 1)
    is_prime[0] = is_prime[1] = 0
    i = 2
    while i * i <= n:
        if is_prime[i]:
            is_prime[i * i::i] = bytes(len(range(i * i, n + 1, i)))
        i += 1
    return [i for i in range(n + 1) if is_prime[i]]


limit = int(sys.argv[1]) if len(sys.argv) > 1 else 1_000_000
start = time.perf_counter()
primes = sieve(limit)
took = time.perf_counter() - start
print(f"{len(primes)} primes below {limit:,} in {took:.3f} s")
print("the last ten:", primes[-10:])
twins = sum(1 for a, b in zip(primes, primes[1:]) if b - a == 2)
print(f"{twins} pairs of twin primes")
