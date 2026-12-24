// Misc: Object.prototype.toString, globalThis, Object.is, wrapper objects, Reflect basics, getters
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }
const tag = (v) => Object.prototype.toString.call(v);

show("toString Array", tag([]));
show("toString Null", tag(null));
show("toString Undefined", tag(undefined));
show("toString Date", tag(new Date(0)));
show("toString RegExp", tag(/x/));
show("toString Function", tag(function () {}));
show("toString arrow", tag(() => {}));
show("toString class", tag(class {}));
show("toString Number", tag(1));
show("toString String", tag(""));
show("toString Boolean", tag(true));
show("toString Symbol", tag(Symbol()));
show("toString Object", tag({}));
show("toString Error", tag(new TypeError()));
show("toString arguments", (function () { return tag(arguments); })());
show("toString Map/Set", tag(new Map()) + " " + tag(new Set()));
show("toString Promise", tag(Promise.resolve()));
show("toString generator", tag((function* () {})()));
show("toString boxed", tag(new String("a")) + " " + tag(new Number(1)));
show("toString null-proto", tag(Object.create(null)));

show("typeof globalThis", typeof globalThis);
show("globalThis.Math === Math", globalThis.Math === Math);
show("globalThis.globalThis", globalThis.globalThis === globalThis);
globalThis.myGlobal = "set on globalThis";
show("global property visible as identifier", myGlobal);
show("undefined is not writable", (() => { undefined = 5; return typeof undefined; })());
show("NaN global", typeof NaN + " " + Number.isNaN(globalThis.NaN));
show("Infinity global", globalThis.Infinity);

show("Object.is(NaN, NaN)", Object.is(NaN, NaN));
show("Object.is(0, -0)", Object.is(0, -0));
show("Object.is(-0, -0)", Object.is(-0, -0));
show("Object.is('a', 'a')", Object.is("a", "a"));
show("Object.is(null, undefined)", Object.is(null, undefined));

show("typeof new String", typeof new String("a"));
show("typeof String()", typeof String("a"));
show("new Number(5) + 1", new Number(5) + 1);
show("new Number(5) === 5", new Number(5) === 5);
show("new Boolean(false) truthy", new Boolean(false) ? "truthy" : "falsy");
show("new Boolean(false).valueOf()", new Boolean(false).valueOf());
show("new String('ab')[1]", new String("ab")[1]);
showJ("boxed string keys", Object.keys(new String("ab")));
show("primitive property set ignored", (() => { const p = "str"; p.custom = 1; return p.custom; })());
show("primitive method auto-boxing", (5).toFixed(1) + " " + "x".toUpperCase() + " " + true.toString());
show("Number.prototype extension", (() => { Number.prototype.double = function () { return this * 2; }; const r = (21).double(); delete Number.prototype.double; return r; })());
show("String.prototype extension", (() => { String.prototype.shout = function () { return this.toUpperCase() + "!"; }; const r = "hey".shout(); delete String.prototype.shout; return r; })());
show("Array.prototype extension", (() => { Array.prototype.last = function () { return this[this.length - 1]; }; const r = [1, 2, 3].last(); delete Array.prototype.last; return r; })());

show("2 ** 3 ** 2 right assoc", 2 ** 3 ** 2);
show("(-2) ** 2", (-2) ** 2);
show("in with arrays", (0 in [1]) + " " + (1 in [1]) + " " + ("length" in []));
const holey = [1, 2, 3];
delete holey[1];
show("delete on array leaves hole", holey.length + " " + (1 in holey) + " " + J(holey));
show("includes vs indexOf NaN", [NaN].includes(NaN) + " " + [NaN].indexOf(NaN));
show("String(Symbol('x'))", String(Symbol("x")));
const tObj = { toString() { return "TS"; } };
show("template with toString object", `<${tObj}>`);
const chain = { a: { b: () => ({ c: () => "deep call" }) } };
show("chained optional calls", chain.a?.b?.()?.c?.());
show("chained optional missing", chain.x?.b?.()?.c?.());
let nul = null;
nul ??= { created: true };
showJ("nullish assignment", nul);
let s1 = "first", s2 = "second";
[s1, s2] = [s2, s1];
show("destructuring swap", s1 + " " + s2);
const objGS = {};
let internal = 1;
Object.defineProperty(objGS, "val", { get: () => internal * 100, set: (v) => { internal = v; }, enumerable: true });
objGS.val = 7;
show("defineProperty getter/setter", objGS.val + " " + J(objGS));

showJ("Reflect.ownKeys", Reflect.ownKeys({ b: 1, a: 2, 1: 3 }));
show("Reflect.has", Reflect.has({ x: 1 }, "x") + " " + Reflect.has({}, "toString"));
show("Reflect.get", Reflect.get({ x: 5 }, "x"));
show("Reflect.get with receiver", Reflect.get({ get g() { return this.v; } }, "g", { v: "receiver" }));
show("Reflect.set", (() => { const o = {}; const ok = Reflect.set(o, "k", 1); return ok + " " + o.k; })());
show("Reflect.set non-writable", Reflect.set(Object.freeze({ k: 1 }), "k", 2));
show("Reflect.apply", Reflect.apply(Math.max, null, [1, 5, 2]));
show("Reflect.getPrototypeOf", Reflect.getPrototypeOf([]) === Array.prototype);
show("Reflect.defineProperty", Reflect.defineProperty({}, "x", { value: 1 }));
show("Reflect.deleteProperty", Reflect.deleteProperty({ x: 1 }, "x"));
show("Reflect.construct simple", Reflect.construct(Date, [0]).getTime());
show("toString tag Reflect", tag(Reflect));

show("indirect eval", (0, eval)("var evalVar = 6 * 7; evalVar"));
show("indirect eval defines global", typeof evalVar);
show("eval of expression", (0, eval)("[1, 2, 3].map(x => x * 2).join('')"));
show("eval returns last value", (0, eval)("1; 2; 'last'"));
show("Function constructor", new Function("x", "return x * x")(9));
show("comma operator returns last", (1, 2, "three"));
show("void operator", void "anything");
show("grouping returns reference", (() => { const o = { f() { return this === o; } }; return (o.f)(); })());
show("chained comparisons via &&", (() => { const x = 5; return 1 < x && x < 10; })());
show("octal-like string to number", Number("010") + " " + parseInt("010"));
show("number with leading zeros literal", 0.5 + 0.25);
show("label + object literal ambiguity", (() => { return { a: 1 }.a; })());
show("ASI return", (() => {
  return
  42;
})());
show("ASI with ++", (() => { let a = 1, b = 2; a
  ++b; return a + " " + b; })());
show("getter on class prototype enumerable?", Object.getOwnPropertyDescriptor(class { get x() { return 1; } }.prototype, "x").enumerable);
show("Array.prototype.toString on non-array", Array.prototype.toString.call({ join: () => "custom join" }));
showJ("Object.entries on string", Object.entries("ab"));
show("deep copy via JSON", (() => { const a = { x: [1, { y: 2 }] }; const b = JSON.parse(JSON.stringify(a)); b.x[1].y = 3; return a.x[1].y + " " + b.x[1].y; })());
