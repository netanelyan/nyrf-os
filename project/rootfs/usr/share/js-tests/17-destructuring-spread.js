// Object destructuring, spread, rest, optional chaining
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

const user = { id: 1, name: "Ann", address: { city: "Paris", zip: "75001" }, tags: ["a", "b"] };
const { id, name } = user;
show("basic", id + " " + name);
const { name: userName, missing = "default" } = user;
show("rename and default", userName + " " + missing);
const { address: { city, country = "FR" } } = user;
show("nested with default", city + " " + country);
const { tags: [firstTag, ...otherTags] } = user;
show("nested array", firstTag + " " + J(otherTags));
const { id: _ignored, ...restProps } = user;
showJ("object rest", restProps);
const { a = 1, b = a + 1, c = a + b } = { a: 5 };
show("defaults referencing earlier", a + " " + b + " " + c);
const { n = "def" } = { n: null };
show("null does not trigger default", n);
const { u = "def" } = { u: undefined };
show("undefined triggers default", u);
const { ["na" + "me"]: computed } = user;
show("computed key destructure", computed);
const { length } = "hello";
show("destructure string length", length);
const { 0: zero, 2: two } = ["z", "o", "t"];
show("index keys", zero + two);
let p, q;
({ p, q = 9 } = { p: 1 });
show("assignment destructure", p + " " + q);
const target = {};
({ x: target.first, y: target["second"] } = { x: 10, y: 20 });
showJ("destructure into properties", target);
const arrTarget = [];
[arrTarget[1], arrTarget[0]] = ["one", "zero"];
showJ("destructure into elements", arrTarget);
try { const { z } = null; } catch (e) { show("destructure null", e.name); }
try { const [w] = {}; } catch (e) { show("array-destructure non-iterable", e.name); }
let defaultCalls = 0;
const sideDefault = () => { defaultCalls++; return "d"; };
const { e1 = sideDefault(), e2 = sideDefault() } = { e1: "given" };
show("default evaluated lazily", e1 + e2 + " calls=" + defaultCalls);

function params({ a, b = 2 } = {}, [c, d] = [3, 4]) { return [a, b, c, d].join(","); }
show("param destructuring", params({ a: 1 }));
show("param defaults", params());
show("param partial", params({ a: "x", b: "y" }, ["z"]));
const pairs = [[1, "one"], [2, "two"]];
show("destructure in for-of", pairs.map(([num, word]) => num + "=" + word).join("&"));
const objs = [{ k: "a", v: 1 }, { k: "b", v: 2 }];
let joined = "";
for (const { k, v } of objs) joined += k + v;
show("for-of object destructure", joined);

const s1 = { a: 1, b: 2 };
const s2 = { b: 3, c: 4 };
showJ("spread merge", { ...s1, ...s2 });
show("spread override order", J({ ...s1, a: "first?" }) + " " + J({ a: "later", ...s1 }));
showJ("spread null/undefined", { ...null, ...undefined, z: 1 });
showJ("spread string", { ..."hi" });
showJ("spread array into object", { ...["x", "y"] });
showJ("spread copies own enumerable only", { ...Object.create({ inherited: 1 }, { own: { value: 2, enumerable: true } }) });
let getterRuns = 0;
const withGetter = { get g() { getterRuns++; return "gv"; } };
const copied = { ...withGetter };
show("spread invokes getter once", getterRuns + " " + typeof Object.getOwnPropertyDescriptor(copied, "g").value);
const shallow = { inner: { v: 1 } };
const copy = { ...shallow };
copy.inner.v = 2;
show("spread is shallow", shallow.inner.v);
showJ("array spread", [0, ...[1, 2], ...new Set([3]), ..."45"]);
show("spread in call", Math.max(...[1, 5, 3], 4));
showJ("spread empty", [...[], ...""]);
function collect(...all) { return all.length + ":" + J(all); }
show("spread args into rest", collect(...[1, 2], 3, ...[4]));

const data = { a: { b: { c: 42 } }, arr: [{ v: "first" }], fn() { return "called"; }, nul: null };
show("a?.b?.c", data?.a?.b?.c);
show("missing?.b", data.missing?.b);
show("missing?.b.c.d (short-circuit whole chain)", data.missing?.b.c.d);
show("nul?.x", data.nul?.x);
show("arr?.[0]?.v", data.arr?.[0]?.v);
show("arr?.[5]?.v", data.arr?.[5]?.v);
const key = "a";
show("computed optional", data?.[key]?.b?.c);
show("fn?.()", data.fn?.());
show("missingFn?.()", data.missingFn?.());
show("method?.() on undefined object", data.missing?.fn());
let calls = 0;
const counter = () => { calls++; return "k"; };
const nothing = null;
nothing?.[counter()];
show("optional short-circuits arguments", calls);
show("optional with nullish", data.missing?.x ?? "fallback");
show("optional call keeps this", { v: 7, get() { return this.v; } }.get?.());
show("delete with optional", delete data?.a?.b?.c);
showJ("after optional delete", data.a);
try { data.missing.b; } catch (e) { show("non-optional access", e.name); }
try { data.notAFunction?.(); data.nul.x?.(); } catch (e) { show("optional call on null object", e.name); }
try { (void 0)(); } catch (e) { show("call undefined", e.name); }
