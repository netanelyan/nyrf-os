// Property descriptors, freeze/seal/preventExtensions, property order, for-in
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

const o = {};
Object.defineProperty(o, "ro", { value: 1, writable: false, enumerable: true, configurable: false });
o.ro = 2;
show("non-writable sloppy assign ignored", o.ro);
(function () {
  "use strict";
  try { o.ro = 3; show("strict assign", "no error"); } catch (e) { show("strict assign non-writable", e.name); }
})();
showJ("descriptor", Object.getOwnPropertyDescriptor(o, "ro"));
try { Object.defineProperty(o, "ro", { value: 5 }); } catch (e) { show("redefine non-configurable", e.name); }
show("delete non-configurable sloppy", delete o.ro);
(function () {
  "use strict";
  try { delete o.ro; } catch (e) { show("strict delete non-configurable", e.name); }
})();

Object.defineProperty(o, "hidden", { value: "h", enumerable: false });
showJ("non-enumerable not in keys", Object.keys(o));
showJ("but in getOwnPropertyNames", Object.getOwnPropertyNames(o));
showJ("non-enumerable not in JSON", o);
showJ("defaults of defineProperty", Object.getOwnPropertyDescriptor(o, "hidden"));
show("propertyIsEnumerable", o.propertyIsEnumerable("hidden") + " " + o.propertyIsEnumerable("ro"));

let backing = 0;
Object.defineProperty(o, "acc", {
  get() { return backing * 10; },
  set(v) { backing = v; },
  enumerable: true,
  configurable: true,
});
o.acc = 4;
show("accessor get", o.acc);
const accDesc = Object.getOwnPropertyDescriptor(o, "acc");
showJ("accessor descriptor keys", Object.keys(accDesc).sort());
Object.defineProperty(o, "getOnly", { get() { return "g"; } });
o.getOnly = "changed";
show("getter-only sloppy assign ignored", o.getOnly);
(function () {
  "use strict";
  try { o.getOnly = "x"; } catch (e) { show("strict assign getter-only", e.name); }
})();

const multi = Object.defineProperties({}, {
  a: { value: 1, enumerable: true },
  b: { value: 2, enumerable: false },
  c: { get() { return this.a + 100; }, enumerable: true },
});
show("defineProperties", J(multi) + " b=" + multi.b);
showJ("getOwnPropertyDescriptors keys", Object.keys(Object.getOwnPropertyDescriptors(multi)));
const configurableToggle = {};
Object.defineProperty(configurableToggle, "w", { value: 1, writable: true, configurable: false });
Object.defineProperty(configurableToggle, "w", { value: 2 });
show("non-configurable but writable can change value", configurableToggle.w);
Object.defineProperty(configurableToggle, "w", { writable: false });
show("writable true->false allowed", Object.getOwnPropertyDescriptor(configurableToggle, "w").writable);

const fr = Object.freeze({ a: 1, inner: { b: 2 } });
fr.a = 99;
fr.newProp = 1;
delete fr.a;
fr.inner.b = 3;
showJ("frozen", fr);
show("isFrozen", Object.isFrozen(fr));
show("inner not frozen", Object.isFrozen(fr.inner));
(function () {
  "use strict";
  try { fr.a = 2; } catch (e) { show("strict write frozen", e.name); }
  try { fr.z = 2; } catch (e) { show("strict add to frozen", e.name); }
})();
const se = Object.seal({ a: 1 });
se.a = 2;
se.b = 3;
delete se.a;
showJ("sealed", se);
show("isSealed", Object.isSealed(se));
show("sealed isFrozen", Object.isFrozen(se));
const ne = Object.preventExtensions({ a: 1 });
ne.b = 2;
delete ne.a;
show("preventExtensions", J(ne) + " " + Object.isExtensible(ne));
show("empty non-extensible is frozen", Object.isFrozen(Object.preventExtensions({})));
show("freeze primitive", Object.freeze(5));
show("frozen array push", (() => { const a = Object.freeze([1]); try { a.push(2); } catch (e) { return e.name; } return "no error"; })());

const order = {};
order.b = 1;
order[10] = 1;
order.a = 1;
order[2] = 1;
order[Symbol("s")] = 1;
order["-5"] = 1;
order["007"] = 1;
order[4294967294] = 1;
order["1.5"] = 1;
order.c = 1;
showJ("property order", Object.keys(order));
show("Reflect.ownKeys count", Reflect.ownKeys(order).length);
show("symbols last in ownKeys", typeof Reflect.ownKeys(order)[Reflect.ownKeys(order).length - 1]);
const reAdded = { x: 1, y: 2 };
delete reAdded.x;
reAdded.x = 3;
showJ("re-added goes last", Object.keys(reAdded));

const base = { inherited: 1 };
const derived = Object.create(base);
derived.own1 = 1;
derived.own2 = 2;
Object.defineProperty(derived, "hiddenOwn", { value: 1, enumerable: false });
const forIn = [];
for (const key in derived) forIn.push(key);
show("for-in own then inherited", forIn.join(","));
const ownOnly = [];
for (const key in derived) if (Object.prototype.hasOwnProperty.call(derived, key)) ownOnly.push(key);
show("for-in hasOwnProperty filter", ownOnly.join(","));
const shadowed = Object.create({ s: "proto" });
shadowed.s = "own";
const shadowKeys = [];
for (const key in shadowed) shadowKeys.push(key);
show("for-in shadowed key once", shadowKeys.join(","));
const arrForIn = [];
for (const i in ["a", "b", "c"]) arrForIn.push(typeof i + i);
show("for-in on array gives string indices", arrForIn.join(","));
const strForIn = [];
for (const i in "hey") strForIn.push(i);
show("for-in on string", strForIn.join(","));
let nullLoop = 0;
for (const i in null) nullLoop++;
for (const i in undefined) nullLoop++;
show("for-in null/undefined no iterations", nullLoop);
const deleteDuring = { a: 1, b: 2, c: 3 };
const seen = [];
for (const key in deleteDuring) { seen.push(key); if (key === "a") delete deleteDuring.b; }
show("delete during for-in skips", seen.join(","));
showJ("getOwnPropertyNames of array", Object.getOwnPropertyNames(["x", "y"]));
show("getOwnPropertyNames of function has length", Object.getOwnPropertyNames(function f(a) {}).includes("length"));
showJ("array length descriptor", Object.getOwnPropertyDescriptor([1, 2], "length"));
