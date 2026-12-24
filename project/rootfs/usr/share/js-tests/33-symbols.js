// Symbols: creation, registry, property keys, well-known symbols
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

const s1 = Symbol("desc");
const s2 = Symbol("desc");
show("typeof", typeof s1);
show("unique", s1 === s2);
show("description", s1.description);
show("no description", Symbol().description);
show("empty description", JSON.stringify(Symbol("").description));
show("String(symbol)", String(s1));
show("toString()", s1.toString());
show("Symbol() toString", Symbol().toString());
try { s1 + ""; } catch (e) { show("implicit string conversion", e.name); }
try { `${s1}`; } catch (e) { show("template conversion", e.name); }
try { s1 * 1; } catch (e) { show("number conversion", e.name); }
show("truthy", !!s1);
show("Object(symbol) type", typeof Object(s1));
show("Object(symbol) == symbol", Object(s1) == s1);

const r1 = Symbol.for("app.key");
const r2 = Symbol.for("app.key");
show("Symbol.for same", r1 === r2);
show("Symbol.for differs from Symbol()", Symbol.for("x") === Symbol("x"));
show("keyFor registered", Symbol.keyFor(r1));
show("keyFor unregistered", Symbol.keyFor(s1));
show("registered description", r1.description);

const obj = { regular: 1, [s1]: "symbol value", [r1]: "registered" };
obj[s2] = "second";
show("symbol property access", obj[s1] + " / " + obj[s2]);
showJ("not in Object.keys", Object.keys(obj));
showJ("not in JSON", obj);
show("not in for-in", (() => { const k = []; for (const x in obj) k.push(x); return k.join(","); })());
show("getOwnPropertySymbols count", Object.getOwnPropertySymbols(obj).length);
show("getOwnPropertySymbols descriptions", Object.getOwnPropertySymbols(obj).map(s => s.description).join(","));
show("Reflect.ownKeys", Reflect.ownKeys(obj).map(String).join(","));
show("in operator", (s1 in obj) + " " + (Symbol("desc") in obj));
show("hasOwnProperty", obj.hasOwnProperty(s1));
show("spread copies symbols", Object.getOwnPropertySymbols({ ...obj }).length);
show("assign copies symbols", Object.getOwnPropertySymbols(Object.assign({}, obj)).length);
show("Object.entries skips symbols", Object.entries(obj).length);
const hidden = Symbol("hidden");
class WithSymbol { constructor() { this[hidden] = 42; } reveal() { return this[hidden]; } static [Symbol.for("static")]() { return "static sym"; } }
show("symbol as quasi-private", new WithSymbol().reveal() + " " + J(new WithSymbol()));
show("static symbol method", WithSymbol[Symbol.for("static")]());

class Countdown {
  constructor(n) { this.n = n; }
  *[Symbol.iterator]() { for (let i = this.n; i > 0; i--) yield i; }
}
show("Symbol.iterator", [...new Countdown(3)].join(","));

const money = {
  amount: 42,
  [Symbol.toPrimitive](hint) { return hint === "number" ? this.amount : hint === "string" ? "$" + this.amount : "default:" + this.amount; },
};
show("toPrimitive number", +money);
show("toPrimitive string", String(money));
show("toPrimitive template", `${money}`);
show("toPrimitive default (+)", money + "");
show("toPrimitive default (==)", money == "default:42");
show("toPrimitive arithmetic", money * 2);
show("toPrimitive comparison", money > 41);
const badPrim = { [Symbol.toPrimitive]() { return {}; } };
try { +badPrim; } catch (e) { show("toPrimitive returning object", e.name); }

class Tagged { get [Symbol.toStringTag]() { return "MyTag"; } }
show("Symbol.toStringTag", Object.prototype.toString.call(new Tagged()));
show("toStringTag in String()", String(new Tagged()));
show("toStringTag plain", Object.prototype.toString.call({ [Symbol.toStringTag]: "Plain" }));
show("built-in toStringTags", [Symbol.prototype, Map.prototype, Promise.prototype, JSON, Math].map(x => Object.prototype.toString.call(x)).join(" "));

const spreadable = { length: 2, 0: "a", 1: "b", [Symbol.isConcatSpreadable]: true };
showJ("Symbol.isConcatSpreadable", [1].concat(spreadable));
const notSpread = [3, 4];
notSpread[Symbol.isConcatSpreadable] = false;
show("isConcatSpreadable false", [1].concat(notSpread).length);
show("well-known symbols are symbols", [Symbol.iterator, Symbol.asyncIterator, Symbol.toPrimitive, Symbol.toStringTag].every(s => typeof s === "symbol"));
show("well-known descriptions", [Symbol.iterator, Symbol.toPrimitive, Symbol.toStringTag].map(s => s.description).join(","));
show("well-known not registered", Symbol.keyFor(Symbol.iterator));
try { new Symbol(); } catch (e) { show("new Symbol", e.name); }
show("symbol as Map key", new Map([[s1, "m"]]).get(s1));
show("symbol in Set", new Set([s1, s1, s2]).size);
show("Object.defineProperty with symbol", (() => { const o = {}; Object.defineProperty(o, s1, { value: 5, enumerable: false }); return o[s1] + " " + Object.getOwnPropertySymbols(o).length; })());
show("symbol keyed getter", ({ get [s1]() { return "getter via symbol"; } })[s1]);
show("Symbol.prototype.description getter", typeof Object.getOwnPropertyDescriptor(Symbol.prototype, "description").get);
show("symbol valueOf", s1.valueOf() === s1);
show("Object(sym).valueOf()", Object(s1).valueOf() === s1);
show("JSON.stringify(symbol)", JSON.stringify(s1));
show("JSON.stringify symbol in array", JSON.stringify([s1]));
