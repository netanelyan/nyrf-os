// Template literals, tagged templates, String.raw
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }

const name = "World", n = 3;
show("basic", `Hello, ${name}!`);
show("expression", `${n} * 2 = ${n * 2}`);
show("nested template", `outer ${`inner ${n + 1}`} done`);
show("deep nesting", `a${`b${`c${n}`}`}`);
show("ternary inside", `${n > 2 ? "big" : "small"}`);
show("function call inside", `${[1, 2, 3].map(x => `<${x}>`).join("")}`);
show("multiline", `line1
line2`);
show("escapes", `tab\tnewline\\n backtick \` dollar \${not}`);
show("dollar without brace", `$5 and $ {x}`);
show("object toString", `${{ toString() { return "custom"; } }}`);
show("array", `${[1, [2, 3]]}`);
show("null and undefined", `${null}-${undefined}`);
show("number formatting", `${0.1 + 0.2}|${1e21}|${1 / 3}`);
show("unicode escape", `\u00e9\u{1F600}`);
show("empty template", ``);
show("only substitution", `${42}`);
show("typeof template", typeof `x`);

function tag(strings, ...values) {
  return JSON.stringify({ strings: Array.from(strings), raw: Array.from(strings.raw), values });
}
show("tag basic", tag`a${1}b${2}c`);
show("tag leading sub", tag`${"x"}`);
show("tag no subs", tag`plain`);
show("tag raw escapes", tag`line\n${"v"}\t`);
show("tag strings frozen", (s => Object.isFrozen(s))`x`);
show("tag strings is array", (s => Array.isArray(s))`x`);
show("tag raw frozen", (s => Object.isFrozen(s.raw))`x`);
function identity(s) { return s; }
const first = (() => identity`same`);
show("same call site same object", first() === first());
show("different call sites differ", identity`same` === identity`same`);

function upper(strings, ...vals) {
  return strings.reduce((acc, str, i) => acc + str + (i < vals.length ? String(vals[i]).toUpperCase() : ""), "");
}
show("upper tag", upper`hi ${name}, you are ${"great"}!`);

function html(strings, ...vals) {
  const esc = (v) => String(v).replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" })[c]);
  let out = strings[0];
  for (let i = 0; i < vals.length; i++) out += esc(vals[i]) + strings[i + 1];
  return out;
}
show("html escape tag", html`<p title="${'a"b'}">${"<b>&</b>"}</p>`);

show("String.raw", String.raw`C:\new\table${1 + 1}\x`);
show("String.raw length", String.raw`\n`.length);
show("String.raw unicode kept", String.raw`\u0041`);
show("String.raw call form", String.raw({ raw: ["a", "b", "c"] }, 1, 2, 3));
show("String.raw call form short", String.raw({ raw: "xyz" }, "-", "+"));

const obj = { tag(strings, v) { return this.prefix + strings[0] + v; }, prefix: ">" };
show("method as tag keeps this", obj.tag`val:${5}`);
show("tag returning function", ((s) => (x) => s[0] + x)`pre-`("post"));
const counter = { count: 0 };
const t2 = `${counter.count++}${counter.count++}${counter.count++}`;
show("substitutions evaluated left to right", t2);
show("template with method chain", `${"abc".toUpperCase().split("").join(".")}`);
function invalidEscapeTag(s) { return s[0] === undefined ? "cooked undefined, raw " + s.raw[0] : "cooked"; }
show("invalid escape in tagged template", invalidEscapeTag`\unicode`);
