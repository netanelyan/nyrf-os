// Basics: declarations, scoping, TDZ, hoisting, closures, IIFEs, recursion, typeof, void, comma, ?:
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }

var a = 1;
let b = 2;
const c = 3;
show("var+let+const", a + b + c);

{
  let b = 20;
  const c = 30;
  var a2 = b + c;
  show("inner block let", b);
  show("inner block const", c);
}
show("outer let after block", b);
show("outer const after block", c);
show("var leaks out of block", a2);

if (true) { var fromIf = "if-var"; let notLeaked = 1; }
show("var from if", fromIf);
show("let from if is gone", typeof notLeaked);

for (var vi = 0; vi < 3; vi++) {}
show("var loop counter after loop", vi);
for (let li = 0; li < 3; li++) {}
show("let loop counter after loop", typeof li);

try {
  const k = 1;
  k = 2;
  show("const reassigned", "no error");
} catch (e) {
  show("const reassign error", e.name);
}

const frozenRef = { n: 1 };
frozenRef.n = 2;
show("const object is mutable", frozenRef.n);

try {
  x1;
  let x1 = 5;
} catch (e) {
  show("TDZ read", e.name);
}
try {
  tdzVar = 3;
  let tdzVar;
} catch (e) {
  show("TDZ write", e.name);
}
try {
  (function () { typeof tdz2; let tdz2 = 1; })();
} catch (e) {
  show("typeof in TDZ", e.name);
}
show("typeof undeclared", typeof totallyUndeclaredName);
try {
  totallyUndeclaredName;
} catch (e) {
  show("read undeclared", e.name);
  show("read undeclared instanceof", e instanceof ReferenceError);
}

show("hoisted var before init", typeof hoisted);
show("hoisted var value", hoisted);
var hoisted = 5;
show("hoisted var after init", hoisted);
show("hoisted function call", hoistedFn());
function hoistedFn() { return "hoisted!"; }
show("function expression not hoisted", typeof notHoisted);
var notHoisted = function () { return 1; };
show("function expression after", typeof notHoisted);

function shadow() {
  var a = "local";
  return a;
}
show("shadowed", shadow());
show("global untouched", a);

function makeCounter() {
  let n = 0;
  return { inc: function () { return ++n; }, get: function () { return n; } };
}
const c1 = makeCounter(), c2 = makeCounter();
c1.inc(); c1.inc(); c1.inc(); c2.inc();
show("closure c1", c1.get());
show("closure c2", c2.get());

function adder(x) { return function (y) { return function (z) { return x + y + z; }; }; }
show("curried closure", adder(1)(2)(3));

const iife = (function (x) { return x * 2; })(21);
show("iife", iife);
const arrowIife = ((x) => x + 1)(1);
show("arrow iife", arrowIife);
!function () { show("bang iife", "ran"); }();
(function named() { show("named iife sees itself", typeof named); })();
show("named iife not outside", typeof named);

function fact(n) { return n <= 1 ? 1 : n * fact(n - 1); }
show("fact 10", fact(10));
show("fact 20", fact(20));
function depth(n) { return n === 0 ? 0 : 1 + depth(n - 1); }
show("recursion depth 1000", depth(1000));
function isEven(n) { return n === 0 ? true : isOdd(n - 1); }
function isOdd(n) { return n === 0 ? false : isEven(n - 1); }
show("mutual recursion isEven(10)", isEven(10));
show("mutual recursion isOdd(7)", isOdd(7));

show("typeof 1", typeof 1);
show("typeof 'a'", typeof "a");
show("typeof true", typeof true);
show("typeof undefined", typeof undefined);
show("typeof null", typeof null);
show("typeof {}", typeof {});
show("typeof []", typeof []);
show("typeof function", typeof function () {});
show("typeof arrow", typeof (() => 1));
show("typeof class", typeof class {});
show("typeof Symbol()", typeof Symbol("s"));
show("typeof NaN", typeof NaN);
show("typeof new Date", typeof new Date(0));
show("typeof /re/", typeof /re/);
show("typeof typeof 1", typeof typeof 1);
show("typeof Math", typeof Math);
show("typeof JSON", typeof JSON);
show("typeof Object", typeof Object);

show("void 0", void 0);
show("void expr", void (1 + 2));
show("void 0 === undefined", void 0 === undefined);
let cm = (1, 2, 3);
show("comma", cm);
let ci = 0;
let cj = (ci++, ci++, ci);
show("comma side effects", cj);
show("conditional", 5 > 3 ? "yes" : "no");
const sign = (n) => n < 0 ? "neg" : n === 0 ? "zero" : "pos";
show("nested conditional", [sign(-2), sign(0), sign(9)].join(","));
let ternSide = 0;
true ? ternSide++ : ternSide--;
show("conditional side effect", ternSide);
