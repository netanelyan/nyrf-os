// Sloppy-mode (non-strict) behaviour that old web scripts rely on
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }

function blockFunctions() {
  const before = typeof inIf;
  if (true) {
    function inIf() { return "declared in if"; }
  }
  const after = typeof inIf;
  return before + " -> " + after + " -> " + inIf();
}
show("function declared in if block, used after", blockFunctions());
function blockFunctionNotTaken() {
  if (false) { function neverDeclared() {} }
  return typeof neverDeclared;
}
show("function in untaken if block", blockFunctionNotTaken());
function blockFunctionInLoop() {
  const out = [];
  for (let i = 0; i < 2; i++) { function inLoop() { return "loop fn"; } out.push(inLoop()); }
  return out.join(",") + " " + typeof inLoop;
}
show("function declared in loop body", blockFunctionInLoop());

var redeclared = 1;
var redeclared = 2;
show("var redeclaration", redeclared);
var redeclared;
show("var redeclaration without init keeps value", redeclared);
function dupFn() { return "first"; }
function dupFn() { return "second"; }
show("later function declaration wins", dupFn());
function varAndFunction() { var f = "var value"; function f() {} return typeof f; }
show("var assignment overrides function", varAndFunction());
function hoistOrder() { return typeof g; var g = 1; function g() {} }
show("function hoisting beats var hoisting", hoistOrder());

function makeImplicit() { implicitGlobal = "created"; }
makeImplicit();
show("assignment to undeclared creates global", implicitGlobal);
show("implicit global on globalThis", globalThis.implicitGlobal);
show("implicit global is deletable", delete globalThis.implicitGlobal);
show("after delete", typeof implicitGlobal);
function nestedImplicit() { (function () { (function () { deepGlobal = 3; })(); })(); }
nestedImplicit();
show("implicit global from nested function", deepGlobal);
function strictImplicit() { "use strict"; try { strictUndeclared = 1; return "no error"; } catch (e) { return e.name; } }
show("strict mode forbids implicit globals", strictImplicit());
function mixed() { var local = 1; leaked = local + 1; return typeof local; }
mixed();
show("var stays local, undeclared leaks", leaked + " " + typeof local);

function sloppyThis() { return this === globalThis; }
show("sloppy plain call this === globalThis", sloppyThis());
show("sloppy call(null) this === globalThis", sloppyThis.call(null));
show("sloppy call(undefined) this === globalThis", sloppyThis.apply(undefined));
function strictThis() { "use strict"; return this; }
show("strict call(null) this", strictThis.call(null));
function boxedThis() { return typeof this + " " + (this instanceof Number); }
show("sloppy primitive this is boxed", boxedThis.call(7));
function selfPattern() { var self = this; return [1].map(function () { return self.tag; })[0]; }
show("var self = this pattern", selfPattern.call({ tag: "self" }));

show("typeof new String('a')", typeof new String("a"));
show("new String('a') == 'a'", new String("a") == "a");
show("new Number(5) + 1", new Number(5) + 1);
show("new Boolean(false) in if", (new Boolean(false) ? "truthy" : "falsy"));
show("String wrapper length", new String("hello").length);
show("Number wrapper toFixed", new Number(3.14159).toFixed(2));
show("wrapper instanceof", (new String("x") instanceof String) + " " + ("x" instanceof String));

show("arguments.callee", (function () { return typeof arguments.callee; })());
show("arguments.callee recursion", (function (n) { return n <= 1 ? 1 : n * arguments.callee(n - 1); })(5));
function dupParams(a, a) { return a; }
show("duplicate parameter names", dupParams(1, 2));
show("Array.prototype.slice.call(arguments)", (function () { return Array.prototype.slice.call(arguments, 1).join("+"); })(1, 2, 3));
show("assignment to NaN ignored", (function () { NaN = 1; return typeof NaN; })());
show("assignment to undefined ignored", (function () { undefined = 1; return typeof undefined; })());
show("write to non-writable ignored", (function () { var o = Object.freeze({ a: 1 }); o.a = 2; return o.a; })());
show("delete unqualified var", (function () { var v = 1; return delete v; })());
show("feature detection typeof", typeof someUndefinedApi === "undefined" ? "fallback" : "native");
show("eval JSON-ish", (0, eval)("(" + '{"a":[1,2],"b":"c"}' + ")").a.length);
show("escape", escape("a b+c/é"));
show("unescape", unescape("%41%20%u0042"));
show("new Array(n).join", new Array(4).join("ab"));
show("old-style string padding", ("000" + 7).slice(-3));
show("parseInt without radix (decimal)", parseInt("08") + parseInt("09"));
show("substr negative", "abcdef".substr(-3, 2));

function Widget(name) { this.name = name; }
Widget.prototype = {
  constructor: Widget,
  render: function () { return "<" + this.name + "/>"; },
};
Widget.create = function (n) { return new Widget(n); };
show("prototype object literal pattern", Widget.create("btn").render());
show("instanceof with replaced prototype", new Widget("x") instanceof Widget);
var Module = (function () {
  var privateCount = 0;
  function increment() { privateCount++; }
  return { inc: function () { increment(); return this; }, count: function () { return privateCount; } };
})();
show("revealing module pattern", Module.inc().inc().count());
var ns = ns || {};
ns.sub = ns.sub || {};
ns.sub.value = "namespaced";
show("namespace pattern", ns.sub.value);
show("for-in with hasOwnProperty guard", (function () {
  function Base() { this.own = 1; }
  Base.prototype.inherited = 2;
  var b = new Base(), keys = [];
  for (var k in b) if (b.hasOwnProperty(k)) keys.push(k);
  return keys.join(",");
})());
show("var in for loop function scope", (function () { for (var i = 0; i < 3; i++) {} return i; })());
show("callbacks with var in loop share binding", (function () { var fs = []; for (var i = 0; i < 3; i++) fs.push(function () { return i; }); return fs[0]() + fs[2](); })());
show("var hoisting in function", (function () { x = 5; var x; return x; })());
show("function expression hoisting", (function () { try { return fe(); } catch (e) { return e.name; } var fe = function () { return "no"; }; })());
show("octal-free numeric strings", Number("0755") + " " + parseInt("0x1f"));
show("with-free global lookup", typeof Math.max);
