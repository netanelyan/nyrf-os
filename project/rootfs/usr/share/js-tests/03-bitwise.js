// Bitwise operators: ToInt32/ToUint32 conversions, shifts, negative numbers, large values
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }

show("5 & 3", 5 & 3);
show("5 | 3", 5 | 3);
show("5 ^ 3", 5 ^ 3);
show("~5", ~5);
show("~-1", ~-1);
show("~0", ~0);
show("~~3.7", ~~3.7);
show("~~-3.7", ~~-3.7);
show("-6 & 0xff", -6 & 0xff);
show("-1 & -2", -1 & -2);
show("-8 | 3", -8 | 3);
show("-8 ^ -1", -8 ^ -1);
show("1 << 31", 1 << 31);
show("1 << 32", 1 << 32);
show("1 << 33", 1 << 33);
show("5 << -1", 5 << -1);
show("1 << 30", 1 << 30);
show("-1 >> 1", -1 >> 1);
show("-1 >>> 0", -1 >>> 0);
show("-1 >>> 28", -1 >>> 28);
show("-16 >> 2", -16 >> 2);
show("-16 >>> 2", -16 >>> 2);
show("-17 >> 2", -17 >> 2);
show("1024 >> 3", 1024 >> 3);
show("0xFFFFFFFF | 0", 0xFFFFFFFF | 0);
show("0xFFFFFFFF >>> 0", 0xFFFFFFFF >>> 0);
show("4294967296 | 0", 4294967296 | 0);
show("4294967297 | 0", 4294967297 | 0);
show("2147483648 | 0", 2147483648 | 0);
show("(2147483647 + 1) | 0", (2147483647 + 1) | 0);
show("-2147483649 | 0", -2147483649 | 0);
show("1e21 | 0", 1e21 | 0);
show("2**53 | 0", 2 ** 53 | 0);
show("(2**53 + 2) | 0", (2 ** 53 + 2) | 0);
show("1e10 | 0", 1e10 | 0);
show("-1e10 | 0", -1e10 | 0);
show("NaN | 0", NaN | 0);
show("Infinity | 0", Infinity | 0);
show("-Infinity >>> 0", -Infinity >>> 0);
show("-0 | 0 is +0", Object.is(-0 | 0, 0));
show("'12' & 10", "12" & 10);
show("'0x0f' | 0", "0x0f" | 0);
show("null | 5", null | 5);
show("undefined | 5", undefined | 5);
show("true << 4", true << 4);
show("[7] ^ 2", [7] ^ 2);
show("3.9 >> 0", 3.9 >> 0);
show("-3.9 >> 0", -3.9 >> 0);
show("3.9 >>> 0", 3.9 >>> 0);
show("0x12345678 >>> 16", 0x12345678 >>> 16);
show("0x12345678 & 0xffff", 0x12345678 & 0xffff);
show("0xdeadbeef ^ 0", 0xdeadbeef ^ 0);
show("0xdeadbeef >>> 0", 0xdeadbeef >>> 0);
show("(-5 >>> 0).toString(2)", (-5 >>> 0).toString(2));
show("(-5 >>> 0).toString(16)", (-5 >>> 0).toString(16));
show("12 & -12 (lowest bit)", 12 & -12);
show("shift count mod 32: 1 << 35", 1 << 35);
show("-1 >>> 32", -1 >>> 32);
show("-1 >>> 31", -1 >>> 31);

function popcount(n) { let c = 0; n = n >>> 0; while (n) { c += n & 1; n >>>= 1; } return c; }
show("popcount 255", popcount(255));
show("popcount -1", popcount(-1));
show("popcount 0x80000001", popcount(0x80000001));

function hash(str) {
  let h = 2166136261;
  for (let i = 0; i < str.length; i++) {
    h ^= str.charCodeAt(i);
    h = Math.imul(h, 16777619);
  }
  return h >>> 0;
}
show("fnv1a 'hello'", hash("hello"));
show("fnv1a ''", hash(""));
show("fnv1a 'The quick brown fox'", hash("The quick brown fox"));

let flags = 0;
const READ = 1, WRITE = 2, EXEC = 4;
flags |= READ | EXEC;
show("flags has READ", (flags & READ) !== 0);
show("flags has WRITE", (flags & WRITE) !== 0);
flags &= ~READ;
show("flags after clear READ", flags);
flags ^= WRITE;
show("flags after toggle WRITE", flags);
