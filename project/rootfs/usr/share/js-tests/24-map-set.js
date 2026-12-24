// Map, Set, WeakMap, WeakSet
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

const m = new Map();
show("set returns map", m.set("a", 1) === m);
m.set("b", 2).set("c", 3);
show("size", m.size);
show("get", m.get("b"));
show("get missing", m.get("zzz"));
show("has", m.has("a") + " " + m.has("A"));
show("delete existing", m.delete("a"));
show("delete missing", m.delete("a"));
show("size after delete", m.size);
m.set("b", 20);
showJ("overwrite keeps position", [...m.keys()]);
m.set("a", 1);
showJ("re-added goes to end", [...m.keys()]);
const objKey = {}, fnKey = function () {}, arrKey = [1];
m.set(objKey, "object").set(fnKey, "function").set(arrKey, "array");
show("object keys by identity", m.get(objKey) + " " + m.get(fnKey) + " " + m.get(arrKey) + " " + m.get([1]));
m.set(NaN, "nan");
show("NaN key", m.get(NaN));
m.set(0, "zero");
show("-0 and +0 same key", m.get(-0));
show("1 vs '1' different keys", new Map([[1, "num"], ["1", "str"]]).size);
m.set(null, "null").set(undefined, "undef");
show("null/undefined keys", m.get(null) + " " + m.get(undefined) + " " + m.has(undefined));
const fe = [];
new Map([["x", 1], ["y", 2]]).forEach((v, k, map) => fe.push(k + "=" + v + ":" + map.size));
show("forEach (value, key, map)", fe.join(" "));
const fo = [];
for (const [k, v] of new Map([["p", 1], ["q", 2]])) fo.push(k + v);
show("for-of destructured", fo.join(","));
showJ("spread to array", [...new Map([["k", "v"]])]);
show("Map from entries", new Map(Object.entries({ a: 1, b: 2 })).get("b"));
showJ("Object.fromEntries(map)", Object.fromEntries(new Map([["a", 1], ["b", [2]]])));
m.clear();
show("clear", m.size + " " + m.has("b"));
try { new Map([1, 2]); } catch (e) { show("Map from non-entries", e.name); }
showJ("Map.groupBy", [...Map.groupBy([1, 2, 3, 4, 5], x => x % 2 === 0 ? "even" : "odd")]);
const counts = new Map();
for (const ch of "mississippi") counts.set(ch, (counts.get(ch) || 0) + 1);
showJ("char counts", [...counts]);
show("sorted by count", [...counts].sort((a, b) => b[1] - a[1] || (a[0] < b[0] ? -1 : 1)).map(([k, v]) => k + v).join(""));

const s = new Set([1, 2, 2, 3, 3, 3]);
show("Set dedupe size", s.size);
show("add returns set", s.add(4) === s);
s.add(1);
show("add existing no-op", s.size);
show("has", s.has(2) + " " + s.has("2"));
show("delete", s.delete(2) + " " + s.delete(2));
showJ("order", [...s]);
s.add(NaN).add(NaN);
show("NaN once", s.size);
s.add(-0);
show("-0 stored as 0", Object.is([...s].pop(), 0));
const sfe = [];
new Set(["a", "b"]).forEach((v, k, set) => sfe.push(v + k + set.size));
show("Set forEach (v, v, set)", sfe.join(","));
showJ("Set from string", [...new Set("hello")]);
const A = new Set([1, 2, 3, 4]), B = new Set([3, 4, 5]);
showJ("union", [...new Set([...A, ...B])]);
showJ("intersection", [...A].filter(x => B.has(x)));
showJ("difference", [...A].filter(x => !B.has(x)));
showJ("symmetric difference", [...A].filter(x => !B.has(x)).concat([...B].filter(x => !A.has(x))));
show("subset", [...new Set([3, 4])].every(x => A.has(x)));
const objs = new Set();
const o1 = { id: 1 };
objs.add(o1).add(o1).add({ id: 1 });
show("Set of objects by identity", objs.size);
s.clear();
show("Set clear", s.size);
const delDuring = new Set([1, 2, 3, 4]);
const seen = [];
for (const v of delDuring) { seen.push(v); if (v === 1) delDuring.delete(3); if (v === 2) delDuring.add(5); }
show("mutate during iteration", seen.join(","));

const wm = new WeakMap();
const wk1 = {}, wk2 = function () {};
wm.set(wk1, "one").set(wk2, "two");
show("WeakMap get", wm.get(wk1) + " " + wm.get(wk2));
show("WeakMap has", wm.has(wk1) + " " + wm.has({}));
show("WeakMap delete", wm.delete(wk1) + " " + wm.has(wk1));
try { wm.set("str", 1); } catch (e) { show("WeakMap primitive key", e.name); }
show("WeakMap has no size", wm.size);
const ws = new WeakSet();
ws.add(wk1);
show("WeakSet has", ws.has(wk1) + " " + ws.has(wk2));
try { ws.add(1); } catch (e) { show("WeakSet primitive", e.name); }
const priv = new WeakMap();
class Person { constructor(n) { priv.set(this, { n }); } get name() { return priv.get(this).n; } }
show("WeakMap private data", new Person("Zed").name);
show("toString tags", [new Map(), new Set(), new WeakMap(), new WeakSet()].map(x => Object.prototype.toString.call(x)).join(" "));
show("Map keys iterator toString", Object.prototype.toString.call(new Map().keys()));
const lru = new Map();
function touch(k) { if (lru.has(k)) { const v = lru.get(k); lru.delete(k); lru.set(k, v); } else { lru.set(k, k.toUpperCase()); if (lru.size > 3) lru.delete(lru.keys().next().value); } }
["a", "b", "c", "a", "d", "b", "e"].forEach(touch);
showJ("LRU via Map order", [...lru.keys()]);
