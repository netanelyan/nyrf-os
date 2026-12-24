// Generators: yield, yield*, next(value), return(), throw(), infinite generators
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

function* simple() { yield 1; yield 2; return 3; }
const g = simple();
showJ("next 1", g.next());
showJ("next 2", g.next());
showJ("next return value", g.next());
showJ("next after done", g.next());
showJ("spread ignores return value", [...simple()]);
show("typeof generator fn", typeof simple);
show("generator object toString", Object.prototype.toString.call(simple()));
show("generator is iterator of itself", (() => { const x = simple(); return x[Symbol.iterator]() === x; })());

function* lazy() { show("lazy body started", "yes"); yield "a"; }
const lz = lazy();
show("before first next", "body not run");
lz.next();

function* echo() {
  const a = yield "first";
  const b = yield "got " + a;
  return "end " + b;
}
const e = echo();
showJ("next(value) 1", e.next("ignored"));
showJ("next(value) 2", e.next("A"));
showJ("next(value) 3", e.next("B"));

function* counter() { let i = 0; while (true) { const reset = yield i++; if (reset) i = 0; } }
const c = counter();
c.next(); c.next(); c.next();
show("infinite with reset", c.next(true).value + " " + c.next().value);

function* inner() { yield "i1"; yield "i2"; return "inner-ret"; }
function* outer() { yield "o1"; const r = yield* inner(); yield "inner returned " + r; yield* ["x", "y"]; yield* "hi"; }
showJ("yield*", [...outer()]);

function* fib() { let [a, b] = [0, 1]; while (true) { yield a; [a, b] = [b, a + b]; } }
const fibs = [];
for (const f of fib()) { if (f > 100) break; fibs.push(f); }
show("infinite fib with break", fibs.join(","));
function* take(n, it) { for (const v of it) { if (n-- <= 0) return; yield v; } }
function* map(fn, it) { for (const v of it) yield fn(v); }
function* filter(fn, it) { for (const v of it) if (fn(v)) yield v; }
showJ("pipeline", [...take(5, map(x => x * x, filter(x => x % 2, fib())))]);

const rg = simple();
rg.next();
showJ("return(v)", rg.return("early"));
showJ("after return", rg.next());
showJ("return on fresh generator", simple().return("fresh"));

function* twoStep() { yield 1; yield 2; }
const wf = twoStep();
wf.next();
show("return mid-way", J(wf.return("r")) + " then " + J(wf.next()));

function* catcher() {
  while (true) {
    try { yield "waiting"; } catch (err) { yield "caught " + err; }
  }
}
const ct = catcher();
ct.next();
showJ("throw() caught inside", ct.throw("boom"));
showJ("continues after catch", ct.next());
const unc = simple();
unc.next();
try { unc.throw(new Error("uncaught")); } catch (err) { show("throw() uncaught propagates", err.message); }
showJ("generator done after uncaught throw", unc.next());
try { simple().throw(new Error("fresh")); } catch (err) { show("throw on fresh generator", err.message); }

function* delegatingThrow() { yield* catcher(); }
const dt = delegatingThrow();
dt.next();
showJ("throw forwarded through yield*", dt.throw("fwd"));

function* genArgs(...args) { for (const a of args) yield a * 2; }
showJ("generator with args", [...genArgs(1, 2, 3)]);
const obj = { *items() { yield* Object.keys(this); }, a: 1, b: 2 };
showJ("generator method", [...obj.items()]);
class Tree {
  constructor(v, ...kids) { this.v = v; this.kids = kids; }
  *[Symbol.iterator]() { yield this.v; for (const k of this.kids) yield* k; }
}
const tree = new Tree(1, new Tree(2, new Tree(3)), new Tree(4, new Tree(5), new Tree(6)));
showJ("recursive generator tree walk", [...tree]);
function* gen2() { const x = yield; show("received", x); }
const g2 = gen2();
g2.next();
g2.next("payload");
show("generator this", (function* () { yield this.k; }).call({ k: "ctx" }).next().value);
try { new simple(); } catch (err) { show("new on generator", err.name); }
const genExpr = function* () { yield* [1, 2]; };
showJ("generator expression", Array.from(genExpr()));
function* permutations(arr) {
  if (arr.length <= 1) { yield arr; return; }
  for (let i = 0; i < arr.length; i++) {
    for (const p of permutations([...arr.slice(0, i), ...arr.slice(i + 1)])) yield [arr[i], ...p];
  }
}
show("permutations", [...permutations([1, 2, 3])].map(p => p.join("")).join(" "));
const entriesGen = (function* () { yield ["k1", "v1"]; yield ["k2", "v2"]; })();
showJ("Object.fromEntries(generator)", Object.fromEntries(entriesGen));
show("Map from generator", new Map((function* () { yield [1, 2]; })()).get(1));
function* runningSum() { let total = 0; while (true) total += yield total; }
const rs = runningSum();
rs.next();
rs.next(5); rs.next(10);
show("coroutine running sum", rs.next(20).value);
