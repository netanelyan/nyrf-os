// Arrays: callbacks (find/filter/map/reduce/...), iterators, Array.from, sparse behaviour
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

const nums = [5, 12, 8, 130, 44];
show("find > 10", nums.find(x => x > 10));
show("find none", nums.find(x => x > 1000));
show("findIndex > 10", nums.findIndex(x => x > 10));
show("findIndex none", nums.findIndex(x => x > 1000));
show("findLast > 10", nums.findLast(x => x > 10));
show("findLastIndex > 10", nums.findLastIndex(x => x > 10));
show("findLastIndex none", nums.findLastIndex(x => x < 0));
showJ("filter even", nums.filter(x => x % 2 === 0));
showJ("filter with index", nums.filter((x, i) => i % 2 === 0));
showJ("map double", nums.map(x => x * 2));
showJ("map with index and array", nums.map((x, i, arr) => arr.length - i));
let fe = [];
nums.forEach((x, i) => fe.push(i + ":" + x));
show("forEach", fe.join(" "));
show("forEach returns undefined", [1].forEach(() => 1));
show("reduce sum", nums.reduce((acc, x) => acc + x, 0));
show("reduce no initial", nums.reduce((acc, x) => acc + x));
show("reduce max", nums.reduce((a, b) => Math.max(a, b)));
showJ("reduce to object", ["a", "b", "a"].reduce((acc, k) => { acc[k] = (acc[k] || 0) + 1; return acc; }, {}));
show("reduceRight", ["a", "b", "c"].reduceRight((acc, x) => acc + x));
show("reduceRight with initial", [1, 2, 3].reduceRight((acc, x) => acc + "," + x, "start"));
try { [].reduce((a, b) => a + b); } catch (e) { show("reduce empty no init", e.name); }
show("reduce single no callback call", [42].reduce(() => { throw new Error("no"); }));
show("some > 100", nums.some(x => x > 100));
show("some on empty", [].some(() => true));
show("every > 0", nums.every(x => x > 0));
show("every on empty", [].every(() => false));
let visits = 0;
[1, 2, 3, 4].some(x => { visits++; return x === 2; });
show("some stops early", visits);
showJ("map thisArg", [1, 2].map(function (x) { return x * this.k; }, { k: 10 }));
show("chained", [1, 2, 3, 4, 5, 6].filter(x => x % 2).map(x => x * x).reduce((a, b) => a + b));

const sparse = [1, , 3];
let fcount = 0;
sparse.forEach(() => fcount++);
show("forEach skips holes", fcount);
show("map keeps holes", J(sparse.map(x => x * 2)) + " " + (1 in sparse.map(x => x)));
showJ("filter drops holes", sparse.filter(() => true));
show("find visits holes", (() => { let c = 0; sparse.find(() => { c++; return false; }); return c; })());
show("reduce skips holes", sparse.reduce((acc, x) => acc + "|" + x, "s"));
show("join treats holes as empty", sparse.join("-"));
showJ("spread fills holes", [...sparse]);
showJ("Object.keys of sparse", Object.keys(sparse));

showJ("Array.from string", Array.from("abc"));
showJ("Array.from Set", Array.from(new Set([1, 2, 2, 3])));
showJ("Array.from Map", Array.from(new Map([["a", 1], ["b", 2]])));
showJ("Array.from array-like", Array.from({ length: 3 }));
showJ("Array.from array-like with values", Array.from({ length: 2, 0: "x", 1: "y" }));
showJ("Array.from with map fn", Array.from({ length: 5 }, (_, i) => i * i));
showJ("Array.from map fn with string", Array.from("123", Number));
showJ("Array.from iterable obj", Array.from({ *[Symbol.iterator]() { yield 1; yield 2; } }));
showJ("Array.from arguments", (function () { return Array.from(arguments); })(1, "b"));
showJ("Array.prototype.map.call on string", Array.prototype.map.call("abc", c => c.toUpperCase()));
show("Array.prototype.join.call on array-like", Array.prototype.join.call({ length: 3, 0: "a", 2: "c" }, "+"));

const arr = ["x", "y", "z"];
showJ("keys", [...arr.keys()]);
showJ("values", [...arr.values()]);
showJ("entries", [...arr.entries()]);
const it = arr.values();
let step = it.next();
showJ("iterator first", step);
it.next(); it.next();
showJ("iterator done", it.next());
showJ("keys of sparse include holes", [...[1, , 3].keys()]);
show("for-of with entries", (() => { let s = ""; for (const [i, v] of arr.entries()) s += i + v; return s; })());
show("typeof iterator next", typeof arr[Symbol.iterator]().next);
show("values === Symbol.iterator", Array.prototype.values === Array.prototype[Symbol.iterator]);

const [p, q = 10, ...rest] = [1, undefined, 3, 4, 5];
show("destructure p q rest", p + " " + q + " " + J(rest));
const [, second, , fourth] = [1, 2, 3, 4];
show("destructure with skips", second + " " + fourth);
let x1 = 1, y1 = 2;
[x1, y1] = [y1, x1];
show("swap", x1 + " " + y1);
const [[n1, n2], [n3]] = [[1, 2], [3]];
show("nested destructure", n1 + n2 + n3);
const [d1, d2, d3] = "hi";
show("destructure string", d1 + d2 + " " + d3);
const [e1, e2] = new Set(["s1", "s2"]);
show("destructure set", e1 + e2);
show("toSorted leaves original", (() => { const o = [3, 1, 2]; const s = o.toSorted(); return J(o) + J(s); })());
showJ("toReversed", [1, 2, 3].toReversed());
showJ("with", [1, 2, 3].with(1, "b"));
showJ("toSpliced", [1, 2, 3, 4].toSpliced(1, 2, "x"));
