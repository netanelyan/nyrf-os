// Iteration protocol: custom iterables, for-of, spread, destructuring, built-in iterators
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

class Range {
  constructor(start, end, step = 1) { this.start = start; this.end = end; this.step = step; }
  [Symbol.iterator]() {
    let cur = this.start;
    const { end, step } = this;
    return { next: () => cur < end ? { value: (cur += step) - step, done: false } : { value: undefined, done: true } };
  }
}
const r = new Range(0, 5);
const fo = [];
for (const v of r) fo.push(v);
show("for-of custom iterable", fo.join(","));
showJ("spread custom iterable", [...new Range(1, 10, 3)]);
const [ra, rb, ...rrest] = new Range(10, 15);
show("destructure custom iterable", ra + " " + rb + " " + J(rrest));
showJ("Array.from custom iterable", Array.from(new Range(0, 3), x => x * 10));
show("Set from iterable", new Set(new Range(0, 4)).size);
show("Math.max spread iterable", Math.max(...new Range(0, 7)));
show("reusable iterable", [...r].length + [...r].length);

const manual = { i: 0, next() { return this.i < 3 ? { value: this.i++, done: false } : { done: true }; }, [Symbol.iterator]() { return this; } };
showJ("iterator that is its own iterable", [...manual]);
showJ("exhausted iterator", [...manual]);

let returnCalled = 0;
const closable = {
  [Symbol.iterator]() {
    let n = 0;
    return {
      next() { n++; return { value: n, done: n > 10 }; },
      return() { returnCalled++; return { done: true }; },
    };
  },
};
for (const v of closable) { if (v === 2) break; }
show("break calls return()", returnCalled);
const [first] = closable;
show("destructuring calls return()", returnCalled);
const [...allOf] = closable;
show("exhausting does not call return()", returnCalled + " len=" + allOf.length);
try { for (const v of closable) { throw new Error("inside"); } } catch (e) { show("throw in loop calls return()", returnCalled + " " + e.message); }
outer: for (const a of [1, 2]) { for (const b of closable) { continue outer; } }
show("continue outer calls return()", returnCalled);

const str = "a😀b";
const units = [];
for (let i = 0; i < str.length; i++) units.push(str.charCodeAt(i).toString(16));
show("string by index (code units)", units.join(" "));
const points = [];
for (const ch of str) points.push(ch.codePointAt(0).toString(16));
show("string for-of (code points)", points.join(" "));
const sit = "hi"[Symbol.iterator]();
show("string iterator next", J(sit.next()) + J(sit.next()) + J(sit.next()));

const m = new Map([["x", 1], ["y", 2]]);
showJ("Map default iterator = entries", [...m]);
showJ("Map keys", [...m.keys()]);
showJ("Map values", [...m.values()]);
showJ("Map entries", [...m.entries()]);
const s = new Set(["p", "q"]);
showJ("Set values", [...s.values()]);
showJ("Set keys = values", [...s.keys()]);
showJ("Set entries", [...s.entries()]);
const ai = [7, 8][Symbol.iterator]();
show("array iterator protocol", J(ai.next()) + " " + J(ai.next()) + " " + J(ai.next()));
const arrLive = [1, 2];
const liveIt = arrLive.values();
liveIt.next();
arrLive.push(3);
show("array iterator sees push", J(liveIt.next()) + J(liveIt.next()) + J(liveIt.next()));
const mapLive = new Map([[1, "a"]]);
const mapSeen = [];
for (const [k] of mapLive) { mapSeen.push(k); if (k < 3) mapLive.set(k + 1, "x"); }
show("map iteration sees additions", mapSeen.join(","));
try { for (const x of 123) {} } catch (e) { show("for-of non-iterable", e.name); }
try { [...{}]; } catch (e) { show("spread non-iterable", e.name); }
show("iterator prototype chain", Object.getPrototypeOf(Object.getPrototypeOf([][Symbol.iterator]())) === Object.getPrototypeOf(Object.getPrototypeOf((function* () {})())).__proto__);
show("iterators are iterable", (() => { const it = [1, 2][Symbol.iterator](); return it[Symbol.iterator]() === it; })());

function take(iterable, n) { const out = []; if (n <= 0) return out; for (const v of iterable) { out.push(v); if (out.length >= n) break; } return out; }
const naturals = { [Symbol.iterator]() { let n = 0; return { next: () => ({ value: n++, done: false }) }; } };
showJ("take from infinite iterable", take(naturals, 5));
function zipIter(a, b) {
  const ia = a[Symbol.iterator](), ib = b[Symbol.iterator]();
  return { [Symbol.iterator]() { return this; }, next() { const x = ia.next(), y = ib.next(); return x.done || y.done ? { done: true, value: undefined } : { done: false, value: [x.value, y.value] }; } };
}
showJ("zip iterables", [...zipIter("abc", new Range(1, 100))]);
const entriesObj = { a: 1, b: 2 };
const kv = [];
for (const [k, v] of Object.entries(entriesObj)) kv.push(k + "=" + v);
show("for-of Object.entries", kv.join("&"));
showJ("Array.prototype.entries on sparse", [...["a", , "c"].entries()]);
show("arguments iterable", (function () { return [...arguments].join("|"); })(1, 2, 3));
