// Program: a recursive JSON pretty-printer and parser written in JS, checked against the built-ins
function quote(s) {
  let out = '"';
  for (let i = 0; i < s.length; i++) {
    const c = s.charCodeAt(i);
    const ch = s[i];
    if (ch === '"') out += '\\"';
    else if (ch === "\\") out += "\\\\";
    else if (ch === "\n") out += "\\n";
    else if (ch === "\r") out += "\\r";
    else if (ch === "\t") out += "\\t";
    else if (ch === "\b") out += "\\b";
    else if (ch === "\f") out += "\\f";
    else if (c < 0x20) out += "\\u" + c.toString(16).padStart(4, "0");
    else if (c >= 0xd800 && c <= 0xdbff && i + 1 < s.length && s.charCodeAt(i + 1) >= 0xdc00 && s.charCodeAt(i + 1) <= 0xdfff) { out += ch + s[i + 1]; i++; }
    else if (c >= 0xd800 && c <= 0xdfff) out += "\\u" + c.toString(16).padStart(4, "0");
    else out += ch;
  }
  return out + '"';
}

function pretty(value, indent = "  ", depth = 0) {
  const pad = indent.repeat(depth), inner = indent.repeat(depth + 1);
  if (value === null) return "null";
  if (value && typeof value.toJSON === "function") return pretty(value.toJSON(), indent, depth);
  switch (typeof value) {
    case "number": return Number.isFinite(value) ? String(value) : "null";
    case "boolean": return String(value);
    case "string": return quote(value);
    case "object": {
      if (Array.isArray(value)) {
        if (value.length === 0) return "[]";
        const items = [];
        for (let i = 0; i < value.length; i++) {
          const v = value[i];
          items.push(v === undefined || typeof v === "function" || typeof v === "symbol" ? "null" : pretty(v, indent, depth + 1));
        }
        return "[\n" + items.map(s => inner + s).join(",\n") + "\n" + pad + "]";
      }
      const entries = Object.keys(value)
        .filter(k => value[k] !== undefined && typeof value[k] !== "function" && typeof value[k] !== "symbol")
        .map(k => inner + quote(k) + ": " + pretty(value[k], indent, depth + 1));
      return entries.length ? "{\n" + entries.join(",\n") + "\n" + pad + "}" : "{}";
    }
  }
  return undefined;
}

function parse(text) {
  let i = 0;
  const ws = () => { while (" \t\n\r".includes(text[i]) && i < text.length) i++; };
  const fail = (msg) => { throw new SyntaxError(msg + " at " + i); };
  function value() {
    ws();
    const ch = text[i];
    if (ch === "{") { i++; const o = {}; ws(); if (text[i] === "}") { i++; return o; }
      for (;;) { ws(); if (text[i] !== '"') fail("expected key"); const k = string(); ws(); if (text[i++] !== ":") fail("expected colon"); o[k] = value(); ws();
        if (text[i] === ",") { i++; continue; } if (text[i] === "}") { i++; return o; } fail("expected , or }"); } }
    if (ch === "[") { i++; const a = []; ws(); if (text[i] === "]") { i++; return a; }
      for (;;) { a.push(value()); ws(); if (text[i] === ",") { i++; continue; } if (text[i] === "]") { i++; return a; } fail("expected , or ]"); } }
    if (ch === '"') return string();
    const m = /^-?(?:0|[1-9]\d*)(?:\.\d+)?(?:[eE][+-]?\d+)?/.exec(text.slice(i));
    if (m && m[0]) { i += m[0].length; return Number(m[0]); }
    for (const [lit, v] of [["true", true], ["false", false], ["null", null]]) if (text.startsWith(lit, i)) { i += lit.length; return v; }
    fail("unexpected token " + JSON.stringify(ch ?? "EOF"));
  }
  function string() {
    i++;
    let s = "";
    for (;;) {
      const ch = text[i++];
      if (ch === undefined) fail("unterminated string");
      if (ch === '"') return s;
      if (ch === "\\") {
        const e = text[i++];
        const map = { '"': '"', "\\": "\\", "/": "/", b: "\b", f: "\f", n: "\n", r: "\r", t: "\t" };
        if (e in map) s += map[e];
        else if (e === "u") { const hex = text.slice(i, i + 4); if (!/^[0-9a-fA-F]{4}$/.test(hex)) fail("bad unicode escape"); s += String.fromCharCode(parseInt(hex, 16)); i += 4; }
        else fail("bad escape");
      } else if (ch.charCodeAt(0) < 0x20) fail("control character in string");
      else s += ch;
    }
  }
  const result = value();
  ws();
  if (i < text.length) fail("trailing characters");
  return result;
}

const sample = {
  name: "Widget \"Pro\"",
  version: 3.1,
  tags: ["a", "b\nc", "tab\there", "é😀", "\u0001"],
  nested: { empty: {}, list: [], deep: { deeper: { deepest: [1, [2, [3, null]]] } } },
  flags: [true, false, null],
  numbers: [0, -0, 1e21, 1.5e-7, -42, 0.1 + 0.2, NaN, Infinity],
  skip: undefined,
  fn() {},
  when: new Date(Date.UTC(2020, 1, 29, 12)),
  sparse: [1, , undefined, () => 1],
};
const mine = pretty(sample);
const builtin = JSON.stringify(sample, null, 2);
console.log("pretty matches JSON.stringify(v, null, 2): " + (mine === builtin));
console.log("4-space indent matches: " + (pretty(sample, "    ") === JSON.stringify(sample, null, 4)));
console.log("tab indent matches: " + (pretty(sample, "\t") === JSON.stringify(sample, null, "\t")));
for (const line of mine.split("\n")) console.log("| " + line);
const reparsed = parse(mine);
console.log("parse(pretty) equals JSON.parse: " + (JSON.stringify(reparsed) === JSON.stringify(JSON.parse(builtin))));
const tests = ['{"a":[1,2,{"b":"c"}]}', '  [ ]  ', '"\\u00e9\\n\\ud83d\\ude00"', "-12.5e+3", "[true,false,null]", '{"k":"v",}', "[1 2]", '"unterminated', "01", '{"a" 1}', "nul", '"bad \\x escape"', "[1]x"];
for (const t of tests) {
  let mineRes, builtinRes;
  try { mineRes = JSON.stringify(parse(t)); } catch (e) { mineRes = e.name; }
  try { builtinRes = JSON.stringify(JSON.parse(t)); } catch (e) { builtinRes = e.name; }
  console.log(JSON.stringify(t) + " -> " + mineRes + (mineRes === builtinRes ? " (agrees)" : " (DIFFERS: " + builtinRes + ")"));
}
function stats(v, depth = 0, acc = { objects: 0, arrays: 0, strings: 0, numbers: 0, maxDepth: 0 }) {
  acc.maxDepth = Math.max(acc.maxDepth, depth);
  if (Array.isArray(v)) { acc.arrays++; v.forEach(x => stats(x, depth + 1, acc)); }
  else if (v && typeof v === "object") { acc.objects++; Object.values(v).forEach(x => stats(x, depth + 1, acc)); }
  else if (typeof v === "string") acc.strings++;
  else if (typeof v === "number") acc.numbers++;
  return acc;
}
console.log("stats: " + JSON.stringify(stats(reparsed)));
const big = { rows: Array.from({ length: 100 }, (_, i) => ({ id: i, label: "row" + i, even: i % 2 === 0, score: i / 8 })) };
console.log("big round trip: " + (JSON.stringify(parse(pretty(big))) === JSON.stringify(big)) + " length=" + pretty(big).length);
