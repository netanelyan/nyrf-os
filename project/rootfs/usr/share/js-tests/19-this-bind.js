// this binding: methods, strict functions, arrows, call/apply/bind, new, new.target
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

const obj = {
  name: "obj",
  regular() { return this.name; },
  arrow: () => typeof this,
  nested() { const inner = () => this.name; return inner(); },
  nestedFn() { "use strict"; const self = this; return (function () { return this === undefined && self.name; })(); },
};
show("method this", obj.regular());
show("arrow captures outer this", obj.arrow() === typeof this);
show("arrow inside method", obj.nested());
show("plain inner function strict this undefined", obj.nestedFn());
const strictObj = { m() { "use strict"; return this; } };
const detached = strictObj.m;
show("detached strict method this undefined", detached() === undefined);
function strictThis() { "use strict"; return this === undefined; }
show("strict plain call this undefined", strictThis());
function sloppyThis() { return typeof this; }
show("sloppy plain call this is object", sloppyThis());
function strictPrim() { "use strict"; return typeof this; }
show("strict call with primitive this", strictPrim.call(5));
function sloppyPrim() { return typeof this; }
show("sloppy call with primitive this boxed", sloppyPrim.call(5));

function greet(greeting, punct) { return greeting + ", " + this.name + punct; }
const ann = { name: "Ann" };
show("call", greet.call(ann, "Hi", "!"));
show("apply", greet.apply(ann, ["Hello", "?"]));
show("apply with array-like", greet.apply(ann, { length: 2, 0: "Yo", 1: "." }));
const bound = greet.bind(ann, "Hey");
show("bind partial", bound("..."));
show("bound name", bound.name);
show("bound length", bound.length);
show("bound twice keeps first this", greet.bind(ann).bind({ name: "Other" })("A", "B"));
show("call on bound ignores this", bound.call({ name: "Ignored" }, "#"));
function Point(x, y) { this.x = x; this.y = y; }
const BoundPoint = Point.bind(null, 1);
const bp = new BoundPoint(2);
showJ("new on bound", bp);
show("new bound instanceof original", bp instanceof Point);
show("bound has no prototype", BoundPoint.prototype);
const sumAll = function () { return Array.from(arguments).reduce((a, b) => a + b, 0); };
show("Math.max.apply", Math.max.apply(null, [1, 9, 3]));
show("call with no thisArg strict", (function () { "use strict"; return this; }).call());
show("Function.prototype.call.call", Function.prototype.call.call(function () { return this.v; }, { v: "cc" }));
show("bind with many partials", sumAll.bind(null, 1, 2).bind(null, 3)(4));

const arrowOwner = {
  vals: [1, 2, 3],
  factor: 10,
  scaled() { return this.vals.map(v => v * this.factor); },
  scaledFn() { return this.vals.map(function (v) { return v * this.factor; }, { factor: 100 }); },
};
showJ("arrow in callback keeps this", arrowOwner.scaled());
showJ("thisArg for map callback", arrowOwner.scaledFn());
const arrowBind = (() => typeof this).bind({ x: 1 });
show("bind does not change arrow this", arrowBind() === typeof this);
function outerArgs() { const f = () => arguments[0]; return f("ignored"); }
show("arrow uses outer arguments", outerArgs("outer arg"));

function Ctor() {
  if (!new.target) return "called without new";
  this.made = true;
  this.target = new.target === Ctor;
}
show("new.target undefined", Ctor());
showJ("new.target set", new Ctor());
function ReturnsObject() { this.a = 1; return { b: 2 }; }
showJ("constructor returning object", new ReturnsObject());
function ReturnsPrimitive() { this.a = 1; return 5; }
showJ("constructor returning primitive", new ReturnsPrimitive());
showJ("new without parens", new Ctor);
try { new (() => {})(); } catch (e) { show("new on arrow", e.name); }
try { new obj.regular(); } catch (e) { show("new on method", e.name); }
try { const notFn = {}; notFn(); } catch (e) { show("call non-function", e.name); }
try { null.x; } catch (e) { show("property of null", e.name); }
try { undefined.foo(); } catch (e) { show("method of undefined", e.name); }

function Animal(name) { this.name = name; }
Animal.prototype.speak = function () { return this.name + " makes a sound"; };
Object.defineProperty(Animal.prototype, "upper", { get() { return this.name.toUpperCase(); } });
function Dog(name) { Animal.call(this, name); }
Dog.prototype = Object.create(Animal.prototype);
Dog.prototype.constructor = Dog;
Dog.prototype.speak = function () { return Animal.prototype.speak.call(this) + " (woof)"; };
const rex = new Dog("Rex");
show("prototype inheritance", rex.speak());
show("getter on prototype", rex.upper);
show("instanceof chain", (rex instanceof Dog) + " " + (rex instanceof Animal) + " " + (rex instanceof Object));
show("constructor property", rex.constructor === Dog);
showJ("own keys only name", Object.keys(rex));
show("prototype.constructor default", (function F() {}).prototype.constructor.name);

const counter = { n: 0, inc() { this.n++; return this.n; } };
const incs = [counter.inc.bind(counter), counter.inc.bind(counter)];
incs.forEach(f => f());
show("bound methods mutate owner", counter.n);
const methodRef = { val: 42, get() { return this.val; } };
show("parenthesized method call keeps this", (methodRef.get)());
show("comma expression loses this (strict check)", (function () { "use strict"; const o2 = { m() { return this; } }; return (0, o2.m)() === undefined; })());
