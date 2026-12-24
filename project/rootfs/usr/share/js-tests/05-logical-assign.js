// Logical operators, nullish coalescing, short-circuiting, compound and logical assignment
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }

show("1 && 2", 1 && 2);
show("0 && 2", 0 && 2);
show("'' && 'x'", "" && "x");
show("'' || 'def'", "" || "def");
show("'a' || 'def'", "a" || "def");
show("null ?? 'd'", null ?? "d");
show("undefined ?? 'd'", undefined ?? "d");
show("0 ?? 'd'", 0 ?? "d");
show("'' ?? 'd'", "" ?? "d");
show("false ?? 'd'", false ?? "d");
show("NaN || 7", NaN || 7);
show("NaN ?? 7", NaN ?? 7);
show("(null || undefined) ?? 'x'", (null || undefined) ?? "x");
show("null ?? (0 || 'c')", null ?? (0 || "c"));
show("1 && 0 || 2", 1 && 0 || 2);
show("1 || 0 && 2", 1 || 0 && 2);
show("!!'x'", !!"x");
show("!null", !null);

let calls = [];
function t(name, v) { calls.push(name); return v; }
t("a", false) && t("b", true);
t("c", true) || t("d", true);
t("e", 0) ?? t("f", 1);
t("g", null) ?? t("h", 1);
t("i", 1) && t("j", 0) || t("k", 2);
t("l", undefined) ?? t("m", undefined) ?? t("n", 3);
show("short-circuit calls", calls.join(""));

let sideEffect = 0;
false && sideEffect++;
true || sideEffect++;
"set" ?? sideEffect++;
show("no side effects", sideEffect);

let n = 10;
n += 5; show("+=", n);
n -= 3; show("-=", n);
n *= 2; show("*=", n);
n /= 4; show("/=", n);
n %= 4; show("%=", n);
n **= 3; show("**=", n);
let b = 5;
b <<= 2; show("<<=", b);
b >>= 1; show(">>=", b);
b = -20; b >>>= 28; show(">>>=", b);
b &= 6; show("&=", b);
b |= 9; show("|=", b);
b ^= 3; show("^=", b);
let neg = -64; neg >>= 3; show("-64 >>= 3", neg);
let s = "a"; s += 1; s += null; s += [2, 3]; show("string +=", s);

let la = null; la ??= "set"; show("??= on null", la);
let lb = 0; lb ??= 5; show("??= on 0", lb);
let lc = 0; lc ||= 5; show("||= on 0", lc);
let ld = 1; ld ||= 5; show("||= on 1", ld);
let le = 1; le &&= 9; show("&&= on 1", le);
let lf = 0; lf &&= 9; show("&&= on 0", lf);
let lg; lg ||= lg ??= "nested"; show("nested logical assign", lg);

let setCount = 0;
const obj = { _v: 1, get v() { return this._v; }, set v(x) { setCount++; this._v = x; } };
obj.v ||= 100;
obj.v &&= 2;
obj.v ??= 3;
show("setter calls from logical assign", setCount);
show("obj.v", obj.v);

const cfg = {};
cfg.port ??= 8080;
cfg.port ??= 9090;
cfg.host ||= "localhost";
cfg.debug &&= true;
show("cfg", JSON.stringify(cfg));
show("cfg has debug", "debug" in cfg);

const counts = {};
for (const w of "the cat and the hat and the bat".split(" ")) {
  counts[w] ??= 0;
  counts[w]++;
}
show("word counts", JSON.stringify(counts));

const arr = [null, 0, "", 4];
arr[0] ??= "a"; arr[1] ||= "b"; arr[2] ??= "c"; arr[3] &&= "d";
show("array logical assign", JSON.stringify(arr));

let p, q, r;
p = q = r = 7;
show("chained assignment", p + q + r);
let m = (n = 3) + 1;
show("assignment as expression", m + " " + n);
