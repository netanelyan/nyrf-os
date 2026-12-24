"""Averages and spread of data, after CPython's statistics."""
import math


class StatisticsError(ValueError):
    pass


def _data(data, need=1, what="mean"):
    data = list(data)
    if len(data) < need:
        if need == 1:
            raise StatisticsError(f"{what} requires at least one data point")
        raise StatisticsError(f"{what} requires at least two data points")
    return data


def mean(data):
    data = _data(data)
    total = sum(data)
    n = len(data)
    if all(isinstance(x, int) for x in data):
        q = total / n
        return int(q) if total % n == 0 else q
    return total / n


def fmean(data):
    data = _data(data)
    return math.fsum(data) / len(data)


def median(data):
    data = sorted(data)
    n = len(data)
    if n == 0:
        raise StatisticsError("no median for empty data")
    if n % 2:
        return data[n // 2]
    a, b = data[n // 2 - 1], data[n // 2]
    return (a + b) / 2


def median_low(data):
    data = sorted(data)
    if not data:
        raise StatisticsError("no median for empty data")
    return data[(len(data) - 1) // 2]


def median_high(data):
    data = sorted(data)
    if not data:
        raise StatisticsError("no median for empty data")
    return data[len(data) // 2]


def mode(data):
    data = list(data)
    if not data:
        raise StatisticsError("no mode for empty data")
    counts = {}
    for x in data:
        counts[x] = counts.get(x, 0) + 1
    best = max(counts.values())
    for x in data:
        if counts[x] == best:
            return x


def multimode(data):
    counts = {}
    for x in data:
        counts[x] = counts.get(x, 0) + 1
    if not counts:
        return []
    best = max(counts.values())
    return [x for x, c in counts.items() if c == best]


def _ss(data, c=None):
    if c is None:
        c = sum(data) / len(data)
    return sum((x - c) ** 2 for x in data)


def variance(data, xbar=None):
    data = _data(data, 2, "variance")
    return _ss(data, xbar) / (len(data) - 1)


def pvariance(data, mu=None):
    data = _data(data, 1, "pvariance")
    return _ss(data, mu) / len(data)


def stdev(data, xbar=None):
    return math.sqrt(variance(data, xbar))


def pstdev(data, mu=None):
    return math.sqrt(pvariance(data, mu))


def geometric_mean(data):
    data = _data(data, 1, "geometric_mean")
    return math.exp(math.fsum(math.log(x) for x in data) / len(data))


def harmonic_mean(data):
    data = _data(data, 1, "harmonic_mean")
    return len(data) / sum(1 / x for x in data)


def quantiles(data, *, n=4, method="exclusive"):
    data = sorted(data)
    m = len(data)
    result = []
    for i in range(1, n):
        if method == "inclusive":
            j = i * (m - 1) // n
            delta = i * (m - 1) - j * n
            result.append((data[j] * (n - delta) + data[j + 1] * delta) / n)
        else:
            j = i * (m + 1) // n
            delta = i * (m + 1) - j * n
            j = max(1, min(j, m - 1))
            result.append((data[j - 1] * (n - delta) + data[j] * delta) / n)
    return result
