// Program: sorting algorithm comparison, primes sieve, memoized fibonacci, string building
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }

function lcg(seed) { let s = seed; return () => (s = (s * 48271) % 2147483647); }
const rand = lcg(42);
const data = Array.from({ length: 500 }, () => rand() % 10000);

function bubbleSort(a) {
  a = a.slice(); let swaps = 0;
  for (let i = 0; i < a.length; i++) {
    let swapped = false;
    for (let j = 0; j < a.length - 1 - i; j++) if (a[j] > a[j + 1]) { [a[j], a[j + 1]] = [a[j + 1], a[j]]; swaps++; swapped = true; }
    if (!swapped) break;
  }
  return { a, swaps };
}
function insertionSort(a) {
  a = a.slice();
  for (let i = 1; i < a.length; i++) { const v = a[i]; let j = i - 1; while (j >= 0 && a[j] > v) { a[j + 1] = a[j]; j--; } a[j + 1] = v; }
  return a;
}
function mergeSort(a) {
  if (a.length <= 1) return a;
  const mid = a.length >> 1, l = mergeSort(a.slice(0, mid)), r = mergeSort(a.slice(mid));
  const out = []; let i = 0, j = 0;
  while (i < l.length && j < r.length) out.push(l[i] <= r[j] ? l[i++] : r[j++]);
  return out.concat(l.slice(i), r.slice(j));
}
function quickSort(a) {
  if (a.length <= 1) return a;
  const [p, ...rest] = a;
  return [...quickSort(rest.filter(x => x < p)), p, ...quickSort(rest.filter(x => x >= p))];
}
function heapSort(arr) {
  const a = arr.slice(), n = a.length;
  const sift = (i, size) => {
    for (;;) {
      let m = i; const l = 2 * i + 1, r = l + 1;
      if (l < size && a[l] > a[m]) m = l;
      if (r < size && a[r] > a[m]) m = r;
      if (m === i) return;
      [a[i], a[m]] = [a[m], a[i]]; i = m;
    }
  };
  for (let i = (n >> 1) - 1; i >= 0; i--) sift(i, n);
  for (let end = n - 1; end > 0; end--) { [a[0], a[end]] = [a[end], a[0]]; sift(0, end); }
  return a;
}
function countingSort(a, max) {
  const counts = new Array(max + 1).fill(0);
  for (const v of a) counts[v]++;
  const out = [];
  counts.forEach((c, v) => { for (let i = 0; i < c; i++) out.push(v); });
  return out;
}
const reference = data.slice().sort((x, y) => x - y);
const same = (a) => a.length === reference.length && a.every((v, i) => v === reference[i]);
const bub = bubbleSort(data);
show("data checksum", data.reduce((s, v, i) => (s + v * (i + 1)) % 1000000007, 0));
show("first 8 sorted", reference.slice(0, 8).join(","));
show("last 4 sorted", reference.slice(-4).join(","));
show("bubble sort ok", same(bub.a) + " swaps=" + bub.swaps);
show("insertion sort ok", same(insertionSort(data)));
show("merge sort ok", same(mergeSort(data)));
show("quick sort ok", same(quickSort(data)));
show("heap sort ok", same(heapSort(data)));
show("counting sort ok", same(countingSort(data, 9999)));
show("median", (reference[249] + reference[250]) / 2);
let inversions = 0;
(function countInv(a) {
  if (a.length < 2) return a;
  const mid = a.length >> 1, l = countInv(a.slice(0, mid)), r = countInv(a.slice(mid)), out = [];
  let i = 0, j = 0;
  while (i < l.length && j < r.length) { if (l[i] <= r[j]) out.push(l[i++]); else { inversions += l.length - i; out.push(r[j++]); } }
  return out.concat(l.slice(i), r.slice(j));
})(data);
show("inversions equals bubble swaps", inversions === bub.swaps);
function binarySearch(a, x) { let lo = 0, hi = a.length - 1; while (lo <= hi) { const mid = (lo + hi) >>> 1; if (a[mid] === x) return mid; if (a[mid] < x) lo = mid + 1; else hi = mid - 1; } return -1; }
show("binary search found", reference[binarySearch(reference, reference[123])] === reference[123]);
show("binary search missing", binarySearch(reference, -5));

function sieve(n) {
  const isPrime = new Array(n + 1).fill(true);
  isPrime[0] = isPrime[1] = false;
  for (let i = 2; i * i <= n; i++) if (isPrime[i]) for (let j = i * i; j <= n; j += i) isPrime[j] = false;
  return isPrime.reduce((acc, p, i) => (p && acc.push(i), acc), []);
}
const primes = sieve(10000);
show("primes up to 10000", primes.length);
show("first 10 primes", primes.slice(0, 10).join(","));
show("last 5 primes", primes.slice(-5).join(","));
show("sum of primes < 10000", primes.reduce((a, b) => a + b, 0));
show("twin primes count", primes.filter((p, i) => primes[i + 1] - p === 2).length);
const isPrime = (n) => { if (n < 2) return false; for (let d = 2; d * d <= n; d++) if (n % d === 0) return false; return true; };
show("trial division agrees", primes.every(isPrime) && primes.length === Array.from({ length: 10001 }, (_, i) => i).filter(isPrime).length);
function factorize(n) { const f = []; for (let d = 2; d * d <= n; d++) while (n % d === 0) { f.push(d); n /= d; } if (n > 1) f.push(n); return f; }
show("factorize 360", factorize(360).join("*"));
show("factorize 9999991", factorize(9999991).join("*"));
show("factorize 2^31-1", factorize(2147483647).join("*"));
const gcd = (a, b) => b === 0 ? a : gcd(b, a % b);
show("gcd/lcm", gcd(1071, 462) + " " + (12 * 18) / gcd(12, 18));

const memo = new Map();
function fib(n) { if (n < 2) return n; if (memo.has(n)) return memo.get(n); const v = fib(n - 1) + fib(n - 2); memo.set(n, v); return v; }
show("fib(10)", fib(10));
show("fib(50)", fib(50));
show("fib(78) (largest exact)", fib(78));
show("fib(90) (as double)", fib(90));
show("fib(78) safe", Number.isSafeInteger(fib(78)) + " " + Number.isSafeInteger(fib(79)));
let a = 0, b = 1;
for (let i = 0; i < 90; i++) [a, b] = [b, a + b];
show("iterative fib(90) matches", a === fib(90));

let built = "";
for (let i = 0; i < 10000; i++) built += i % 10;
show("string += 10000 pieces length", built.length);
show("string sample", built.slice(0, 12) + "..." + built.slice(-3));
const parts = [];
for (let i = 0; i < 10000; i++) parts.push("item" + i);
const joined = parts.join(",");
show("joined length", joined.length);
show("joined split back", joined.split(",").length + " " + joined.split(",")[9999]);
show("repeat large", "abc".repeat(5000).length);
let charCount = {};
for (const ch of joined) charCount[ch] = (charCount[ch] || 0) + 1;
show("char histogram", Object.keys(charCount).sort().map(k => k + charCount[k]).join(" "));
const collatz = (n) => { let steps = 0; while (n !== 1) { n = n % 2 ? 3 * n + 1 : n / 2; steps++; } return steps; };
let best = 0, bestN = 0;
for (let n = 1; n < 10000; n++) { const s = collatz(n); if (s > best) { best = s; bestN = n; } }
show("longest collatz under 10000", bestN + " steps=" + best);
function nQueens(n) { let count = 0; const cols = new Set(), d1 = new Set(), d2 = new Set();
  (function place(r) { if (r === n) { count++; return; } for (let c = 0; c < n; c++) { if (cols.has(c) || d1.has(r - c) || d2.has(r + c)) continue; cols.add(c); d1.add(r - c); d2.add(r + c); place(r + 1); cols.delete(c); d1.delete(r - c); d2.delete(r + c); } })(0);
  return count; }
show("8 queens solutions", nQueens(8));
