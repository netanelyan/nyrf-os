// Arrays: sort, flat/flatMap, fill, copyWithin, array subclass-free utilities
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

showJ("default sort numbers (lexicographic)", [10, 9, 1, 100, 25, 2].sort());
showJ("numeric sort asc", [10, 9, 1, 100, 25, 2].sort((a, b) => a - b));
showJ("numeric sort desc", [10, 9, 1, 100, 25, 2].sort((a, b) => b - a));
showJ("sort strings", ["banana", "apple", "Cherry", "apple2", "Apple"].sort());
showJ("sort with undefined", [3, undefined, 1, undefined, 2].sort());
show("sort holes go last", (() => { const a = [3, , 1]; a.sort(); return J(a) + " len=" + a.length + " has2=" + (2 in a); })());
showJ("sort mixed", [true, "b", 1, null, "a", 0].sort());
show("sort returns same array", (() => { const a = [2, 1]; return a.sort() === a; })());
showJ("sort empty", [].sort());
showJ("sort single", [1].sort());
showJ("sort negative numbers default", [-1, -10, 5, -2].sort());
showJ("sort by string length", ["ccc", "a", "bb", "dddd"].sort((a, b) => a.length - b.length));
const people = [
  { name: "Ann", age: 30 }, { name: "Bob", age: 25 }, { name: "Cid", age: 30 },
  { name: "Dee", age: 25 }, { name: "Eve", age: 35 }, { name: "Fay", age: 30 },
  { name: "Gus", age: 25 }, { name: "Hal", age: 35 }, { name: "Ivy", age: 30 },
  { name: "Jon", age: 25 }, { name: "Kim", age: 40 }, { name: "Lou", age: 30 }
];
show("stable sort by age", people.slice().sort((a, b) => a.age - b.age).map(p => p.name).join(","));
show("stable sort desc", people.slice().sort((a, b) => b.age - a.age).map(p => p.name).join(","));
show("multi-key sort", people.slice().sort((a, b) => a.age - b.age || (a.name < b.name ? 1 : -1)).map(p => p.name).join(","));
const many = [];
for (let i = 0; i < 200; i++) many.push({ k: (i * 37) % 10, i });
many.sort((a, b) => a.k - b.k);
let stable = true;
for (let i = 1; i < many.length; i++) if (many[i - 1].k === many[i].k && many[i - 1].i > many[i].i) stable = false;
show("stability 200 items", stable);
show("sorted keys ok", many.every((v, i, arr) => i === 0 || arr[i - 1].k <= v.k));
const words = "the quick brown fox jumps over the lazy dog".split(" ");
show("sort words", words.slice().sort().join(" "));
show("sort words by last char", words.slice().sort((a, b) => a.charCodeAt(a.length - 1) - b.charCodeAt(b.length - 1)).join(" "));
const nums = [];
let seed = 12345;
for (let i = 0; i < 1000; i++) { seed = (seed * 16807) % 2147483647; nums.push(seed % 1000); }
const sorted = nums.slice().sort((a, b) => a - b);
show("1000 numbers sorted", sorted.every((v, i) => i === 0 || sorted[i - 1] <= v));
show("1000 numbers min/max", sorted[0] + " " + sorted[999]);
show("1000 numbers checksum", sorted.reduce((acc, v, i) => (acc + v * (i + 1)) % 1000003, 0));
try { [1, 2].sort("not a function"); } catch (e) { show("sort bad comparator", e.name); }

showJ("flat()", [1, [2, [3, [4]]]].flat());
showJ("flat(2)", [1, [2, [3, [4]]]].flat(2));
showJ("flat(Infinity)", [1, [2, [3, [4, [5]]]]].flat(Infinity));
showJ("flat(0)", [1, [2]].flat(0));
showJ("flat removes holes", [1, , [2, , 3]].flat());
showJ("flatMap", [1, 2, 3].flatMap(x => [x, x * 10]));
showJ("flatMap one level only", [1, 2].flatMap(x => [[x]]));
showJ("flatMap filter-like", [1, 2, 3, 4].flatMap(x => x % 2 ? [] : [x]));
showJ("flatMap split words", ["a b", "c"].flatMap(s => s.split(" ")));

showJ("fill(0)", new Array(4).fill(0));
showJ("fill(7, 1)", [1, 2, 3, 4].fill(7, 1));
showJ("fill(7, 1, 3)", [1, 2, 3, 4].fill(7, 1, 3));
showJ("fill(7, -2)", [1, 2, 3, 4].fill(7, -2));
show("fill shares object", (() => { const a = new Array(2).fill({}); a[0].x = 1; return J(a); })());
showJ("copyWithin(0, 3)", [1, 2, 3, 4, 5].copyWithin(0, 3));
showJ("copyWithin(1, 0, 2)", [1, 2, 3, 4, 5].copyWithin(1, 0, 2));
showJ("copyWithin(-2, 0)", [1, 2, 3, 4, 5].copyWithin(-2, 0));
showJ("copyWithin overlapping", [1, 2, 3, 4, 5].copyWithin(2, 0));

const matrix = [[3, 1], [2, 2], [1, 3]];
showJ("sort arrays by second elem", matrix.slice().sort((a, b) => a[1] - b[1]));
showJ("unique via filter+indexOf", [3, 1, 3, 2, 1].filter((v, i, a) => a.indexOf(v) === i));
showJ("unique via Set", [...new Set([3, 1, 3, 2, 1])]);
showJ("chunk", [1, 2, 3, 4, 5].reduce((acc, v, i) => (i % 2 ? acc[acc.length - 1].push(v) : acc.push([v]), acc), []));
showJ("zip", [1, 2, 3].map((v, i) => [v, "abc"[i]]));
showJ("range", [...Array(5).keys()]);
show("sum of squares", Array.from({ length: 10 }, (_, i) => i + 1).map(x => x * x).reduce((a, b) => a + b));
showJ("groupBy manual", [1, 2, 3, 4, 5, 6].reduce((g, n) => { (g[n % 3] ||= []).push(n); return g; }, {}));
showJ("Object.groupBy", Object.groupBy([1, 2, 3, 4], n => n % 2 ? "odd" : "even"));
show("array equality by JSON", J([1, [2]]) === J([1, [2]]));
show("max via apply", Math.max.apply(null, [3, 7, 2]));
show("reverse string array", ["a", "b", "c"].reverse().join(""));
showJ("sort numeric strings numerically", ["10", "9", "100"].sort((a, b) => a - b));
showJ("sort with three-way comparator", [2, 1].sort((a, b) => (a > b ? 1 : a < b ? -1 : 0)));
