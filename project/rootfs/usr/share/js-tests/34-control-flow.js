// Control flow: loops, labels, switch, break/continue, for-in vs for-of
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }

let out = [];
outer: for (let i = 0; i < 4; i++) {
  for (let j = 0; j < 4; j++) {
    if (j === 2) continue outer;
    if (i === 3) break outer;
    out.push(i + "" + j);
  }
}
show("labeled break/continue", out.join(","));
out = [];
search: for (const row of [[1, 2], [3, 4], [5, 6]]) {
  for (const v of row) { if (v === 4) { out.push("found"); break search; } out.push(v); }
}
show("labeled break in for-of", out.join(","));
out = [];
block: { out.push("a"); if (out.length) break block; out.push("never"); }
show("labeled block break", out.join(","));
out = [];
let w = 0;
loop1: while (w < 3) { w++; let k = 0; while (true) { k++; if (k > w) continue loop1; out.push(w + ":" + k); } }
show("labeled continue in while", out.join(" "));

function sw(x) {
  const r = [];
  switch (x) {
    case 1: r.push("one");
    case 2: r.push("two"); break;
    default: r.push("default");
    case 3: r.push("three");
    case 4: r.push("four"); break;
    case "1": r.push("string one"); break;
  }
  return r.join(">");
}
show("switch 1 falls through", sw(1));
show("switch 2", sw(2));
show("switch 3 falls to 4", sw(3));
show("switch default in middle falls through", sw(99));
show("switch strict equality", sw("1"));
function swExpr(x) { switch (true) { case x < 0: return "neg"; case x === 0: return "zero"; case x < 10: return "small"; default: return "big"; } }
show("switch(true)", [-5, 0, 5, 50].map(swExpr).join(","));
function swScope(x) { switch (x) { case 1: { let y = "block1"; return y; } case 2: { let y = "block2"; return y; } } return "none"; }
show("switch with block scopes", swScope(1) + " " + swScope(2) + " " + swScope(3));
let evalOrder = [];
switch (evalOrder.push("disc"), 2) {
  case (evalOrder.push("c1"), 1): break;
  case (evalOrder.push("c2"), 2): evalOrder.push("body2"); break;
  case (evalOrder.push("c3"), 3): break;
}
show("switch case evaluation order", evalOrder.join(","));
show("switch no match no default", (() => { switch (5) { case 1: return "x"; } return "fell out"; })());

let dw = 0;
do { dw++; } while (dw < 5);
show("do-while", dw);
let dwOnce = 0;
do { dwOnce++; } while (false);
show("do-while runs once", dwOnce);
let wl = 10, wlCount = 0;
while (wl > 0) { wl -= 3; wlCount++; }
show("while", wl + " " + wlCount);
let sum = 0;
for (let i = 0, j = 10; i < j; i++, j--) sum += i * j;
show("comma in for", sum);
let forEmpty = 0;
for (;;) { if (++forEmpty >= 3) break; }
show("for(;;) with break", forEmpty);
let skipOdd = [];
for (let i = 0; i < 10; i++) { if (i % 2) continue; skipOdd.push(i); }
show("continue", skipOdd.join(""));
let nestedCount = 0;
for (let i = 0; i < 10; i++) for (let j = 0; j < 10; j++) if ((i + j) % 3 === 0) nestedCount++;
show("nested loops", nestedCount);

const arr = ["a", "b"];
arr.extra = "x";
const forIn = [], forOf = [];
for (const k in arr) forIn.push(k);
for (const v of arr) forOf.push(v);
show("for-in on array", forIn.join(","));
show("for-of on array", forOf.join(","));
const forOfStr = [];
for (const c of "héy") forOfStr.push(c);
show("for-of string", forOfStr.join("|"));
let mutated = [1, 2, 3];
let visited = [];
for (const v of mutated) { visited.push(v); if (v === 1) mutated.push(4); }
show("for-of sees pushed elements", visited.join(","));
let forVarOuter;
for (var fv of [7, 8]) forVarOuter = fv;
show("for-of with var", fv + " " + forVarOuter);
let ifelse = (n) => { if (n > 10) return "big"; else if (n > 5) return "medium"; else return "small"; };
show("if/else if/else", [20, 7, 1].map(ifelse).join(","));
show("if without braces", (() => { let r = ""; if (true) r += "a"; else r += "b"; if (false) r += "c"; return r; })());
show("dangling else", (() => { let r = "none"; if (true) if (false) r = "inner"; else r = "else binds inner"; return r; })());
let countdown = 3, ticks = [];
while (countdown --> 0) ticks.push(countdown);
show("while countdown", ticks.join(","));
show("loop with return in function", (() => { for (const x of [1, 2, 3]) if (x === 2) return "returned " + x; })());
show("for-in loop variable scope", (() => { const fns = []; for (const k in { a: 1, b: 2 }) fns.push(() => k); return fns.map(f => f()).join(""); })());
show("empty statement loops", (() => { let i = 0; for (; i < 5; i++); return i; })());
let labeledFn = 0;
lbl: for (const x of [1, 2, 3]) { labeledFn += x; continue lbl; }
show("continue label same loop", labeledFn);
