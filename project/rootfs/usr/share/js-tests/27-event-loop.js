// Event loop ordering: sync code, microtasks (promises, queueMicrotask, await), timers.
// Scenarios run one after another: each one's log is flushed by a timer that also starts the next.
const log = [];
const out = (s) => log.push(s);
const scenarios = [];
function scenario(name, fn, wait = 20) { scenarios.push({ name, fn, wait }); }
function runNext() {
  const s = scenarios.shift();
  if (!s) { console.log("all scenarios done"); return; }
  s.fn();
  setTimeout(() => { console.log(s.name + ": " + log.join(" ")); log.length = 0; runNext(); }, s.wait);
}

scenario("classic", () => {
  out("script start");
  setTimeout(() => out("timeout"), 0);
  Promise.resolve().then(() => out("promise1")).then(() => out("promise2"));
  queueMicrotask(() => out("microtask"));
  out("script end");
});

scenario("async/await", () => {
  async function async1() { out("async1 start"); await async2(); out("async1 end"); }
  async function async2() { out("async2"); }
  out("start");
  setTimeout(() => out("setTimeout"), 0);
  async1();
  new Promise((resolve) => { out("promise executor"); resolve(); }).then(() => out("promise then"));
  out("end");
});

scenario("interleaved chains", () => {
  Promise.resolve().then(() => out("a1")).then(() => out("a2")).then(() => out("a3"));
  Promise.resolve().then(() => out("b1")).then(() => out("b2")).then(() => out("b3"));
});

scenario("nested microtasks before timer", () => {
  setTimeout(() => out("T1"), 0);
  queueMicrotask(() => { out("m1"); queueMicrotask(() => { out("m2"); Promise.resolve().then(() => out("m3")); }); });
  out("sync");
});

scenario("microtasks between timers", () => {
  setTimeout(() => { out("t1"); Promise.resolve().then(() => out("t1-micro")); }, 0);
  setTimeout(() => { out("t2"); queueMicrotask(() => out("t2-micro")); }, 0);
});

scenario("timer order", () => {
  setTimeout(() => out("d30"), 30);
  setTimeout(() => out("d10-a"), 10);
  setTimeout(() => out("d20"), 20);
  setTimeout(() => out("d10-b"), 10);
  setTimeout(() => out("d0"), 0);
}, 60);

scenario("resolve with promise", () => {
  const p = Promise.resolve();
  new Promise((r) => r(p)).then(() => out("resolved-with-promise"));
  p.then(() => out("p1")).then(() => out("p2")).then(() => out("p3"));
});

scenario("resolve with thenable", () => {
  const thenable = { then(r) { out("thenable.then called"); r(); } };
  Promise.resolve(thenable).then(() => out("thenable resolved"));
  Promise.resolve().then(() => out("q1")).then(() => out("q2")).then(() => out("q3"));
  out("sync");
});

scenario("async return vs await", () => {
  async function f1() { out("f1 body"); return "x"; }
  async function f2() { out("f2 body"); await null; out("f2 after await"); }
  f1().then(() => out("f1 resolved"));
  f2().then(() => out("f2 resolved"));
  Promise.resolve().then(() => out("plain then"));
  out("sync done");
});

scenario("async returning a promise", () => {
  async function r() { return Promise.resolve(); }
  r().then(() => out("async-returned-promise"));
  Promise.resolve().then(() => out("x1")).then(() => out("x2")).then(() => out("x3")).then(() => out("x4"));
});

scenario("nested timers", () => {
  setTimeout(() => { out("outer"); setTimeout(() => out("inner"), 0); }, 0);
  setTimeout(() => out("sibling"), 0);
}, 30);

scenario("finally/catch order", () => {
  Promise.reject(new Error("e"))
    .finally(() => out("finally"))
    .catch(() => out("catch"))
    .then(() => out("then after catch"));
  Promise.resolve().then(() => out("other1")).then(() => out("other2")).then(() => out("other3")).then(() => out("other4"));
});

scenario("await vs then", () => {
  const resolved = Promise.resolve("v");
  (async () => { await resolved; out("after await"); })();
  resolved.then(() => out("then1")).then(() => out("then2"));
});

scenario("multiple awaits interleave", () => {
  (async () => { out("A0"); await 0; out("A1"); await 0; out("A2"); })();
  (async () => { out("B0"); await 0; out("B1"); await 0; out("B2"); })();
  out("sync");
});

scenario("clearTimeout", () => {
  const id = setTimeout(() => out("cancelled timer ran"), 5);
  setTimeout(() => out("kept timer ran"), 5);
  clearTimeout(id);
});

scenario("promise executor is synchronous", () => {
  out("before");
  new Promise(() => out("executor"));
  out("after");
  Promise.resolve().then(() => out("micro"));
});

runNext();
console.log("sync section finished");
