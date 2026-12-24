// Functions: defaults, rest, spread, arguments, length/name, closures in loops, recursion
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

function defaults(a, b = a * 2, c = a + b) { return [a, b, c].join(","); }
show("defaults referencing earlier params", defaults(1));
show("defaults partially given", defaults(1, 5));
show("undefined triggers default", defaults(1, undefined, 0));
show("null does not trigger default", defaults(1, null));
let evalCount = 0;
function lazyDefault(x = ++evalCount) { return x; }
lazyDefault(); lazyDefault(5); lazyDefault();
show("defaults evaluated per call", evalCount);
function defaultFromOuter(x = outerVal) { return x; }
const outerVal = "outer";
show("default reads outer scope at call time", defaultFromOuter());
function rest(first, ...others) { return first + "|" + J(others) + "|" + others.length; }
show("rest params", rest(1, 2, 3));
show("rest empty", rest(1));
show("spread call", rest(...["a", "b", "c"]));
show("spread with extra", rest(0, ...[1, 2], 3));

function args() { return arguments.length + ":" + Array.prototype.slice.call(arguments).join(","); }
show("arguments object", args(1, "two", 3));
show("arguments no args", args());
function argsIndex() { return arguments[1]; }
show("arguments[1]", argsIndex("a", "b"));
function argsType() { return typeof arguments + " " + Array.isArray(arguments) + " " + Object.prototype.toString.call(arguments); }
show("arguments type", argsType());
function argsSpread() { return [...arguments].reverse().join(""); }
show("spread arguments", argsSpread("a", "b", "c"));
function moreThanParams(a) { return arguments.length + " " + arguments[2]; }
show("more args than params", moreThanParams(1, 2, 3));

show("length plain", (function (a, b, c) {}).length);
show("length with default", (function (a, b = 1, c) {}).length);
show("length with rest", (function (a, ...r) {}).length);
show("length arrow", ((x, y) => x).length);
show("length destructured", (function ({ a }, [b]) {}).length);
function declared() {}
show("name declared", declared.name);
const fnExpr = function () {};
show("name inferred from var", fnExpr.name);
const arrow = () => {};
show("name inferred arrow", arrow.name);
const namedExpr = function inner() {};
show("name of named expression", namedExpr.name);
const objWithMethods = { method() {}, prop: function () {}, arrowProp: () => {}, ["comp" + "uted"]: () => {}, get acc() { return 1; } };
show("method name", objWithMethods.method.name);
show("property function name", objWithMethods.prop.name);
show("arrow property name", objWithMethods.arrowProp.name);
show("computed name", objWithMethods.computed.name);
show("getter name", Object.getOwnPropertyDescriptor(objWithMethods, "acc").get.name);
show("bound name", declared.bind(null).name);
show("anonymous name", (function () {}).name === "");
show("class name", (class Foo {}).name);
show("new Function name", new Function("a", "b", "return a + b").name);
show("new Function works", new Function("a", "b", "return a + b")(2, 3));
show("Function length", new Function("a", "b", "return 1").length);
let late;
late = function () {};
show("name inferred on assignment", late.name);
const sym = Symbol("desc");
const symObj = { [sym]() {} };
show("symbol-keyed method name", symObj[sym].name);

const fnsLet = [];
for (let i = 0; i < 3; i++) fnsLet.push(() => i);
show("closures in let loop", fnsLet.map(f => f()).join(","));
const fnsVar = [];
for (var i = 0; i < 3; i++) fnsVar.push(() => i);
show("closures in var loop", fnsVar.map(f => f()).join(","));
const fnsIife = [];
for (var j = 0; j < 3; j++) fnsIife.push(((jj) => () => jj)(j));
show("closures with IIFE capture", fnsIife.map(f => f()).join(","));
const fnsForOf = [];
for (const v of ["a", "b"]) fnsForOf.push(() => v);
show("closures in for-of", fnsForOf.map(f => f()).join(","));
const fnsMutate = [];
for (let k = 0; k < 3; k++) { fnsMutate.push(() => k); k++; }
show("let loop with body mutation", fnsMutate.map(f => f()).join(","));

function makeAcc() {
  let total = 0;
  return { add: (n) => (total += n), get total() { return total; } };
}
const acc = makeAcc();
acc.add(5); acc.add(10);
show("closure accumulator", acc.total);
function once(fn) { let done = false, r; return (...a) => done ? r : (done = true, r = fn(...a)); }
const init = once((x) => "init " + x);
show("once first", init(1));
show("once second", init(2));
function compose(...fns) { return (x) => fns.reduceRight((v, f) => f(v), x); }
show("compose", compose((x) => x + 1, (x) => x * 2)(5));
function curry(fn) { return function c(...a) { return a.length >= fn.length ? fn(...a) : (...b) => c(...a, ...b); }; }
const add3 = curry((a, b, c) => a + b + c);
show("curry", add3(1)(2)(3) + " " + add3(1, 2)(3) + " " + add3(1)(2, 3));
function memo(fn) { const cache = new Map(); return (n) => cache.has(n) ? cache.get(n) : (cache.set(n, fn(n)), cache.get(n)); }
const fib = memo((n) => n < 2 ? n : fib(n - 1) + fib(n - 2));
show("memo fib(80)", fib(80));
function ackermann(m, n) { return m === 0 ? n + 1 : n === 0 ? ackermann(m - 1, 1) : ackermann(m - 1, ackermann(m, n - 1)); }
show("ackermann(2, 3)", ackermann(2, 3));
function sumTo(n) { return n === 0 ? 0 : n + sumTo(n - 1); }
show("recursion depth 1000", sumTo(1000));
const factorial = function f(n) { return n <= 1 ? 1 : n * f(n - 1); };
show("named function expression recursion", factorial(10));
function hoistInside() { return inner(); function inner() { return "inner hoisted"; } }
show("inner function hoisting", hoistInside());
function returnsUndefined() {}
show("no return value", returnsUndefined());
function earlyReturn(x) { if (x) return "early"; return "late"; }
show("early return", earlyReturn(true) + " " + earlyReturn(false));
show("function properties", (() => { function f() {} f.custom = 5; return f.custom; })());
show("typeof Function.prototype", typeof Function.prototype);
show("instanceof Function", (() => {}) instanceof Function);
show("call with fewer args", ((a, b) => b)(1));
show("IIFE with args", (function (a, b) { return a * b; })(6, 7));
showJ("immediately invoked arrow returning object", (() => ({ k: 1 }))());
