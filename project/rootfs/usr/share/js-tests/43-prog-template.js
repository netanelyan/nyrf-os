// Program: a small template engine built on RegExp replace (variables, filters, loops, conditionals)
const filters = {
  upper: (s) => String(s).toUpperCase(),
  lower: (s) => String(s).toLowerCase(),
  title: (s) => String(s).replace(/\b\w/g, (c) => c.toUpperCase()),
  trim: (s) => String(s).trim(),
  length: (v) => v.length,
  money: (n) => "$" + Number(n).toFixed(2),
  pad: (s, n) => String(s).padStart(Number(n), " "),
  default: (v, d) => (v === undefined || v === null || v === "" ? d : v),
  join: (arr, sep) => arr.join(sep ?? ", "),
  escape: (s) => String(s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]),
  truncate: (s, n) => (String(s).length > Number(n) ? String(s).slice(0, Number(n)) + "…" : String(s)),
};

function lookup(path, ctx) {
  if (path === ".") return ctx["."];
  return path.split(".").reduce((v, k) => (v == null ? undefined : v[k]), ctx);
}

function parseArgs(raw) {
  if (!raw) return [];
  return raw.split(",").map((a) => a.trim()).map((a) => (/^".*"$/.test(a) ? a.slice(1, -1) : /^-?\d+(\.\d+)?$/.test(a) ? Number(a) : a));
}

function evalExpr(expr, ctx) {
  const [head, ...pipes] = expr.split("|").map((s) => s.trim());
  let value = /^".*"$/.test(head) ? head.slice(1, -1) : lookup(head, ctx);
  for (const p of pipes) {
    const m = /^(\w+)(?:\((.*)\))?$/.exec(p);
    if (!m || !filters[m[1]]) throw new Error("Unknown filter: " + p);
    value = filters[m[1]](value, ...parseArgs(m[2]));
  }
  return value;
}

function render(tpl, ctx) {
  let out = tpl.replace(/\{\{#each (\w+(?:\.\w+)*)\}\}([\s\S]*?)\{\{\/each\}\}/g, (_, path, body) => {
    const list = lookup(path, ctx) || [];
    return list.map((item, i) => render(body, { ...ctx, ...(typeof item === "object" ? item : {}), ".": item, "@index": i, "@first": i === 0, "@last": i === list.length - 1 })).join("");
  });
  out = out.replace(/\{\{#if (!?)([\w.@]+)\}\}([\s\S]*?)(?:\{\{else\}\}([\s\S]*?))?\{\{\/if\}\}/g, (_, neg, path, yes, no = "") => {
    let v = path.startsWith("@") ? ctx[path] : lookup(path, ctx);
    if (Array.isArray(v)) v = v.length > 0;
    return render((neg ? !v : !!v) ? yes : no, ctx);
  });
  return out.replace(/\{\{\s*([^{}#\/]+?)\s*\}\}/g, (_, expr) => {
    if (expr.startsWith("@")) return String(ctx[expr]);
    const v = evalExpr(expr, ctx);
    return v === undefined ? "" : String(v);
  });
}

const ctx = {
  user: { name: "ada lovelace", email: "ada@example.com", admin: true },
  site: "  JS Templates  ",
  items: [
    { name: "Widget", price: 9.5, qty: 3 },
    { name: "Gadget <pro>", price: 120, qty: 1 },
    { name: "Doohickey", price: 0.333, qty: 12 },
  ],
  tags: ["fast", "small", "fun"],
  empty: [],
  bio: "Mathematician and writer, chiefly known for her work on the Analytical Engine.",
};

const cases = [
  "Hello, {{ user.name | title }}!",
  "Site: [{{site|trim|upper}}]",
  "Email: {{ user.email }} / missing: [{{ user.phone }}] / default: {{ user.phone | default(\"unknown\") }}",
  "Tags: {{ tags | join(\" · \") }} ({{ tags | length }})",
  "{{#each items}}{{@index}}. {{ name | escape }} x{{ qty }} @ {{ price | money }}{{#if @last}}.{{else}}; {{/if}}{{/each}}",
  "{{#each tags}}<{{ . | upper }}>{{/each}}",
  "{{#if user.admin}}Admin panel{{else}}No access{{/if}} / {{#if !user.admin}}guest{{else}}not guest{{/if}}",
  "{{#if empty}}has items{{else}}empty list{{/if}}",
  "Bio: {{ bio | truncate(30) }}",
  "Padded: [{{ \"7\" | pad(4) }}]",
  "Literal braces stay: { not a tag } and {{ \"quoted\" | upper }}",
  "Lower: {{ \"MiXeD\" | lower }}",
];
for (const c of cases) console.log(render(c, ctx));
const total = ctx.items.reduce((s, i) => s + i.price * i.qty, 0);
console.log(render("Total: {{ total | money }} for {{ count }} lines", { total, count: ctx.items.length }));
try { render("{{ user.name | explode }}", ctx); } catch (e) { console.log("error: " + e.message); }
const page = render(`<ul>
{{#each items}}  <li class="{{#if @first}}first{{else}}item{{/if}}">{{ name | escape }}</li>
{{/each}}</ul>`, ctx);
for (const line of page.split("\n")) console.log("page| " + line);
const vars = new Set();
"{{a}} {{ b.c | upper }} {{#each d}}{{e}}{{/each}}".replace(/\{\{\s*(?:#each\s+)?([\w.]+)/g, (_, v) => vars.add(v));
console.log("variables used: " + [...vars].join(","));
