// JSON.stringify and JSON.parse
function show(label, v) { console.log(label + ": " + v); }
const S = JSON.stringify;

show("primitives", [S(1), S("s"), S(true), S(null), S(undefined), S(NaN), S(Infinity), S(-0)].join(" "));
show("typeof stringify(undefined)", typeof S(undefined));
show("nested", S({ a: [1, { b: 2 }, [3, [4]]], c: { d: { e: "deep" } } }));
show("string escapes", S("quote\" backslash\\ newline\n tab\t cr\r bs\b ff\f"));
show("control chars", S("\u0000\u0007\u001f"));
show("unicode kept", S("héllo 😀 日本"));
show("lone surrogates escaped", S("\udc00x\ud800"));
show("u2028 kept", S(" ").length);
show("forward slash not escaped", S("a/b"));
show("numbers", S([0, -1, 1.5, 1e21, 1e-7, 0.1 + 0.2, 2 ** 53, -1e-300]));
show("undefined/function/symbol in object omitted", S({ a: undefined, b: () => 1, c: Symbol("s"), d: 1 }));
show("undefined/function/symbol in array -> null", S([undefined, () => 1, Symbol("s"), 1]));
show("NaN/Infinity -> null", S({ n: NaN, i: -Infinity }));
show("holes -> null", S([1, , 3]));
show("Date", S({ d: new Date(Date.UTC(2024, 0, 15, 12, 30, 45, 123)) }));
show("invalid Date", S(new Date(NaN)));
show("toJSON", S({ x: { toJSON() { return "custom"; } }, y: 2 }));
show("toJSON receives key", S({ k1: { toJSON(key) { return "key=" + key; } }, arr: [{ toJSON(k) { return "idx=" + k; } }] }));
show("wrappers unwrapped", S([new String("s"), new Number(5), new Boolean(false)]));
show("Map/Set become {}", S([new Map([[1, 2]]), new Set([1])]));
show("RegExp becomes {}", S(/re/g));
show("symbol keys ignored", S({ [Symbol("k")]: 1, normal: 2 }));
show("non-enumerable ignored", S(Object.defineProperty({ a: 1 }, "b", { value: 2 })));
show("inherited ignored", S(Object.create({ inherited: 1 })));
show("key order", S({ b: 1, 2: "two", a: 3, 1: "one" }));
show("array with props", S(Object.assign([1, 2], { extra: true })));
show("indent number", S({ a: 1, b: [1, 2], c: {} , d: [] }, null, 2));
show("indent string", S({ a: { b: 1 } }, null, "--"));
show("indent clamp 10", S({ a: 1 }, null, 20).split("\n")[1].length);
show("indent long string truncated", S([1], null, "abcdefghijklmnop").split("\n")[1]);
show("replacer function", S({ a: 1, b: "two", c: 3, nested: { a: 10 } }, (k, v) => typeof v === "number" ? v * 100 : v));
show("replacer removes keys", S({ keep: 1, drop: 2 }, (k, v) => k === "drop" ? undefined : v));
show("replacer root key empty", S({ x: 1 }, function (k, v) { return k === "" ? { wrapped: v } : v; }));
show("replacer this is holder", S({ a: 1, b: 2 }, function (k, v) { return k === "b" ? this.a + v : v; }));
show("replacer array", S({ a: 1, b: 2, c: { a: 3, d: 4 } }, ["a", "c"]));
show("replacer array order", S({ a: 1, b: 2 }, ["b", "a"]));
show("replacer array numbers", S({ 1: "one", 2: "two" }, [1]));
show("replacer + indent", S({ a: [1], b: 2 }, ["a"], 1));
show("empty containers", S([{}, [], [[]], { a: {} }]));
show("empty containers indented", S({ a: [], b: {} }, null, 2));

show("parse number", JSON.parse("42") + " " + JSON.parse("-0.5e2") + " " + JSON.parse("1E3"));
show("parse -0 is -0", Object.is(JSON.parse("-0"), -0));
show("parse string escapes", S(JSON.parse('"a\\nb\\t\\"q\\" \\u00e9 \\ud83d\\ude00 \\/ \\\\"')));
show("parse literals", [JSON.parse("true"), JSON.parse("false"), JSON.parse("null")].join(","));
show("parse whitespace", S(JSON.parse(" \t\n\r [ 1 , { \"a\" : [ ] } ] \n")));
show("parse nested", JSON.parse('{"a":{"b":{"c":[1,2,{"d":"deep"}]}}}').a.b.c[2].d);
show("parse duplicate keys last wins", JSON.parse('{"a":1,"a":2}').a);
show("parse __proto__ key is own", Object.hasOwn(JSON.parse('{"__proto__":1}'), "__proto__"));
show("parse big number", JSON.parse("12345678901234567890"));
show("parse precise float", JSON.parse("0.1") + JSON.parse("0.2"));
show("parse key order", Object.keys(JSON.parse('{"z":1,"10":2,"a":3,"2":4}')).join(","));
const revived = JSON.parse('{"a":1,"b":{"c":2,"d":[3,4]}}', (k, v) => typeof v === "number" ? v * 10 : v);
show("reviver", S(revived));
const revOrder = [];
JSON.parse('{"x":{"y":1},"z":[2]}', (k, v) => { revOrder.push(k === "" ? "(root)" : k); return v; });
show("reviver order (bottom-up)", revOrder.join(","));
show("reviver deletes", S(JSON.parse('{"a":1,"b":2}', (k, v) => k === "a" ? undefined : v)));
show("reviver date", JSON.parse('{"when":"2024-03-15T10:20:30.000Z"}', (k, v) => k === "when" ? new Date(v) : v).when.getUTCHours());
for (const bad of ["{a:1}", "[1,]", "'single'", "01", "1.", ".5", "NaN", "undefined", '"\t"', "{\"a\" 1}", "[1 2]", "", "  ", "tru", '"\\x41"', "+1", "[", '{"a":1}}']) {
  try { JSON.parse(bad); show("parse " + S(bad), "accepted"); } catch (e) { show("parse " + S(bad), e.name); }
}
const complex = { str: "line\nbreak \"quoted\" é😀", num: [0, -5, 3.25, 1e100], bool: [true, false], nil: null, obj: { nested: { arr: [[], {}, [1, [2, [3]]]] } } };
const round = JSON.parse(S(complex));
show("round trip equal", S(round) === S(complex));
show("round trip indented equal", S(JSON.parse(S(complex, null, 4))) === S(complex));
show("round trip value", round.str === complex.str && round.obj.nested.arr[2][1][1][0] === 3);
show("JSON toString tag", Object.prototype.toString.call(JSON));
show("deep structure", S(JSON.parse(S(Array.from({ length: 50 }).reduce((acc) => [acc], 0)))).length);
show("stringify string object key", S({ [new String("k")]: 1 }));
show("stringify number keys from array-like", S({ length: 2, 0: "a", 1: "b" }));
show("stringify with getter", S({ get computed() { return 6 * 7; } }));
show("stringify boxed in replacer", S({ v: 1 }, (k, v) => k === "v" ? new Number(9) : v));
