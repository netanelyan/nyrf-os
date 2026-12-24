// Objects: literals, computed keys, shorthand, accessors, Object.* helpers, prototypes
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

const k = "dyn";
const x = 1, y = 2;
const o = {
  a: 1,
  "quoted key": 2,
  [k + "amic"]: 3,
  [1 + 1]: "two",
  x, y,
  method() { return this.a + 10; },
  get double() { return this.a * 2; },
  set double(v) { this.a = v / 2; },
  nested: { deep: { value: "found" } },
  42: "answer",
  "": "empty key",
};
showJ("literal JSON", o);
show("computed key", o.dynamic);
show("numeric computed key", o[2]);
show("shorthand", o.x + o.y);
show("method", o.method());
show("getter", o.double);
o.double = 10;
show("setter", o.a);
show("nested", o.nested.deep.value);
show("quoted key access", o["quoted key"]);
show("number key via string", o["42"]);
show("empty key", o[""]);
show("missing prop", o.nope);
show("method name", o.method.name);
show("getter in descriptor", typeof Object.getOwnPropertyDescriptor(o, "double").get);

const target = { a: 1 };
const ret = Object.assign(target, { b: 2 }, null, { a: 3, c: 4 }, "xy");
show("assign returns target", ret === target);
showJ("assign result", target);
showJ("keys", Object.keys({ b: 1, a: 2 }));
showJ("values", Object.values({ b: 1, a: 2 }));
showJ("entries", Object.entries({ b: 1, a: 2 }));
showJ("fromEntries", Object.fromEntries([["x", 1], ["y", 2]]));
showJ("fromEntries Map", Object.fromEntries(new Map([["m", true]])));
showJ("entries/map/fromEntries", Object.fromEntries(Object.entries({ a: 1, b: 2 }).map(([key, v]) => [key.toUpperCase(), v * 10])));
showJ("keys of string", Object.keys("abc"));
showJ("keys of array", Object.keys([5, 6]));

const proto = { greet() { return "hi from " + this.name; }, kind: "proto" };
const child = Object.create(proto);
child.name = "child";
show("Object.create inherits", child.greet());
show("getPrototypeOf", Object.getPrototypeOf(child) === proto);
show("isPrototypeOf", proto.isPrototypeOf(child));
show("own vs inherited", child.hasOwnProperty("name") + " " + child.hasOwnProperty("kind"));
show("in operator inherited", "kind" in child);
show("Object.hasOwn", Object.hasOwn(child, "name") + " " + Object.hasOwn(child, "greet"));
const bare = Object.create(null);
bare.z = 1;
show("null proto has no toString", typeof bare.toString);
show("null proto getPrototypeOf", Object.getPrototypeOf(bare));
showJ("null proto keys", Object.keys(bare));
show("Object.hasOwn on null proto", Object.hasOwn(bare, "z"));
const withProps = Object.create(proto, { id: { value: 7, enumerable: true } });
show("create with descriptors", withProps.id + " " + J(withProps));
const other = { kind: "other" };
Object.setPrototypeOf(child, other);
show("setPrototypeOf", child.kind + " " + typeof child.greet);
show("prototype of literal", Object.getPrototypeOf({}) === Object.prototype);
show("prototype of Object.prototype", Object.getPrototypeOf(Object.prototype));
show("__proto__ literal", Object.getPrototypeOf({ __proto__: proto }) === proto);
show("prototype chain lookup", (() => { const a = { v: "a" }, b = Object.create(a), c = Object.create(b); return c.v; })());
show("shadowing inherited", (() => { const a = { v: 1 }, b = Object.create(a); b.v = 2; return a.v + "," + b.v; })());

const d = { a: 1, b: 2 };
show("delete returns", delete d.a);
showJ("after delete", d);
show("delete missing", delete d.zzz);
show("in after delete", "a" in d);
show("undefined value vs missing", (() => { const u = { p: undefined }; return ("p" in u) + " " + ("q" in u); })());

const counter = {
  count: 0,
  inc() { this.count++; return this; },
};
show("method chaining", counter.inc().inc().inc().count);
const accessor = {
  _items: [],
  get size() { return this._items.length; },
  set item(v) { this._items.push(v); },
};
accessor.item = "a";
accessor.item = "b";
show("setter-only property read", accessor.item);
show("getter size", accessor.size);
showJ("Object.entries skips symbols", Object.entries({ [Symbol("s")]: 1, n: 2 }));
show("toString of object", String({}));
show("toString override", String({ toString() { return "me"; } }));
show("valueOf in arithmetic", ({ valueOf() { return 6; } }) * 7);
show("object as key stringifies", (() => { const m = {}; m[{}] = 1; return J(Object.keys(m)); })());
show("numeric keys normalized", (() => { const m = {}; m[1.0] = "a"; m["1"] = "b"; m[1e3] = "c"; return J(m); })());
show("Object() wrappers", typeof Object(1) + " " + typeof Object("s") + " " + (Object(null) instanceof Object));
showJ("Object.keys order", Object.keys({ b: 1, 2: 1, a: 1, 1: 1, "-1": 1, "01": 1, 1.5: 1 }));
