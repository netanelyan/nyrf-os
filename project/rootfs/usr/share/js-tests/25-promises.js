// Promises: resolve/reject, chaining, catch/finally, combinators
// All output happens asynchronously; each step is sequenced so the order is deterministic.
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

const steps = [];
function step(fn) { steps.push(fn); }

step(() => Promise.resolve(1).then(v => show("resolve then", v)));
step(() => Promise.reject(new Error("no")).catch(e => show("reject catch", e.message)));
step(() => Promise.resolve(2).then(v => v * 10).then(v => v + 1).then(v => show("chain", v)));
step(() => Promise.resolve().then(() => { throw new Error("thrown in then"); }).then(() => show("skipped", "!")).catch(e => show("throw in then caught", e.message)));
step(() => Promise.reject("plain").then(() => "nope", r => "handled by onRejected: " + r).then(v => show("then second arg", v)));
step(() => Promise.reject(1).catch(v => v + 1).then(v => show("catch returns value", v)));
step(() => Promise.resolve("val").finally(() => "ignored").then(v => show("finally passes value", v)));
step(() => Promise.reject(new Error("err")).finally(() => show("finally runs on reject", "yes")).catch(e => show("still rejected", e.message)));
step(() => Promise.resolve(1).finally(() => { throw new Error("finally throws"); }).catch(e => show("finally throw overrides", e.message)));
step(() => Promise.resolve(Promise.resolve("nested")).then(v => show("resolve unwraps", v)));
step(() => { const p = Promise.resolve(5); show("Promise.resolve(p) === p", Promise.resolve(p) === p); });
step(() => new Promise(res => res({ then(r) { r("thenable value"); } })).then(v => show("thenable adopted", v)));
step(() => new Promise((res, rej) => { res("first"); res("second"); rej("third"); }).then(v => show("settles once", v)));
step(() => new Promise(() => { throw new TypeError("executor throw"); }).catch(e => show("executor throw rejects", e.name + " " + e.message)));
step(() => Promise.resolve(3).then(null).then(undefined, null).then(v => show("non-function handlers pass through", v)));
step(() => Promise.resolve().then(() => Promise.resolve("inner promise")).then(v => show("then returns promise", v)));
step(() => {
  const p = new Promise(r => r("shared"));
  return Promise.all([p.then(v => v + "1"), p.then(v => v + "2")]).then(v => show("multiple then on same promise", J(v)));
});

step(() => Promise.all([1, Promise.resolve(2), new Promise(r => setTimeout(() => r(3), 5))]).then(v => show("all", J(v))));
step(() => Promise.all([]).then(v => show("all empty", J(v))));
step(() => Promise.all([Promise.resolve(1), Promise.reject(new Error("bad")), Promise.resolve(3)]).catch(e => show("all rejects", e.message)));
step(() => Promise.allSettled([Promise.resolve(1), Promise.reject("x"), 3]).then(r => show("allSettled", J(r))));
step(() => Promise.race([new Promise(r => setTimeout(() => r("slow"), 30)), new Promise(r => setTimeout(() => r("fast"), 5))]).then(v => show("race", v)));
step(() => Promise.race([Promise.reject(new Error("race reject")), new Promise(r => setTimeout(r, 10))]).catch(e => show("race reject first", e.message)));
step(() => Promise.any([Promise.reject(1), Promise.resolve("any ok"), Promise.resolve("later")]).then(v => show("any", v)));
step(() => Promise.any([Promise.reject(new Error("a")), Promise.reject(new Error("b"))]).catch(e => {
  show("any all rejected name", e.name);
  show("AggregateError instanceof Error", e instanceof AggregateError && e instanceof Error);
  show("errors", e.errors.map(x => x.message).join(","));
}));
step(() => Promise.any([]).catch(e => show("any empty", e.name)));
step(() => {
  const { promise, resolve } = Promise.withResolvers();
  setTimeout(() => resolve("withResolvers"), 1);
  return promise.then(v => show("withResolvers", v));
});
step(() => {
  let resolveOut;
  const p = new Promise(r => { resolveOut = r; });
  setTimeout(() => resolveOut("external resolve"), 1);
  return p.then(v => show("deferred", v));
});
step(() => {
  const order = [];
  const ps = [30, 10, 20].map(ms => new Promise(r => setTimeout(() => { order.push(ms); r(ms); }, ms)));
  return Promise.all(ps).then(v => show("all keeps input order", J(v) + " settle order " + J(order)));
});
step(() => {
  const delay = (ms, v) => new Promise(r => setTimeout(() => r(v), ms));
  return [1, 2, 3].reduce((p, n) => p.then(acc => delay(1, acc + n)), Promise.resolve(0)).then(v => show("sequential reduce", v));
});
step(() => {
  const p = Promise.reject(new Error("handled in same tick"));
  p.catch(e => show("handler attached synchronously", e.message));
  return p.then(() => {}, () => {});
});
step(() => {
  let calls = 0;
  const thenable = { then(res) { calls++; res("t"); } };
  return Promise.resolve(thenable).then(v => show("thenable called once", v + calls));
});
step(() => {
  const p = Promise.resolve(1);
  const chained = p.then(v => v);
  show("then returns new promise", chained !== p && chained instanceof Promise);
});
step(() => show("typeof Promise", typeof Promise + " " + Object.prototype.toString.call(Promise.resolve())));
step(() => {
  const self = new Promise(r => setTimeout(() => r(), 0));
  const cyc = self.then(() => cyc);
  return cyc.catch(e => show("chaining cycle", e.name));
});

let chain = Promise.resolve();
for (const fn of steps) chain = chain.then(fn);
chain.then(() => show("done", steps.length + " steps"));
show("sync code runs first", "yes");
