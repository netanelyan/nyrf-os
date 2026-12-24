// async/await: return values, throwing, await non-promises, loops, arrows, methods
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }
const delay = (ms, v) => new Promise(r => setTimeout(() => r(v), ms));

async function returnsValue() { return 42; }
async function throws() { throw new Error("async boom"); }
async function awaitsNonPromise() { const x = await 5; const y = await "str"; const z = await null; return x + y + z; }
async function awaitThenable() { return await { then(r) { r("thenable"); } }; }
const asyncArrow = async (x) => (await delay(1, x)) * 2;
const asyncExprArrow = async () => "expr";
class Service {
  constructor() { this.calls = 0; }
  async fetch(id) { this.calls++; await delay(1); return { id, calls: this.calls }; }
  static async create() { const s = new Service(); await null; return s; }
}
const obj = { async method() { return "obj method " + typeof this.method; } };

async function main() {
  const p = returnsValue();
  show("async returns promise", p instanceof Promise);
  show("awaited value", await p);
  try { await throws(); } catch (e) { show("caught async throw", e.message); }
  show("throws returns rejected promise", await throws().catch(e => "rejected: " + e.message));
  show("await non-promise", await awaitsNonPromise());
  show("await thenable", await awaitThenable());
  show("async arrow", await asyncArrow(21));
  show("async expression arrow", await asyncExprArrow());
  const svc = await Service.create();
  showJ("async method", await svc.fetch(7));
  showJ("async method again", await svc.fetch(8));
  show("object async method", await obj.method());

  const seq = [];
  for (const ms of [3, 1, 2]) seq.push(await delay(ms, ms));
  showJ("await in for-of (sequential)", seq);
  const par = await Promise.all([3, 1, 2].map(ms => delay(ms, ms * 10)));
  showJ("parallel with Promise.all", par);
  let total = 0;
  for (let i = 0; i < 5; i++) total += await i;
  show("await in classic for", total);
  let w = 0;
  while (w < 3) { w = await (w + 1); }
  show("await in while", w);
  const mapped = await Promise.all([1, 2, 3].map(async (x) => { await null; return x * x; }));
  showJ("async map callback", mapped);
  const results = [];
  await [1, 2, 3].reduce(async (prev, x) => { await prev; await delay(1); results.push(x); }, Promise.resolve());
  showJ("async reduce sequential", results);

  try {
    await Promise.all([delay(1, "ok"), Promise.reject(new RangeError("range"))]);
  } catch (e) { show("await Promise.all rejection", e.name); }
  const settled = await Promise.allSettled([throws(), returnsValue()]);
  show("allSettled with async fns", settled.map(s => s.status).join(","));

  async function withFinally() {
    try { await delay(1); throw new Error("inner"); }
    catch (e) { return "caught " + e.message; }
    finally { show("async finally ran", "yes"); }
  }
  show("try/catch/finally in async", await withFinally());
  async function finallyOverride() { try { return "try"; } finally { await null; } }
  show("finally with await keeps return", await finallyOverride());
  async function nested() { return await (async () => await (async () => "deep")())(); }
  show("nested async", await nested());
  async function rethrow() { try { await throws(); } catch (e) { throw new Error("wrapped: " + e.message); } }
  show("rethrow", await rethrow().catch(e => e.message));
  async function returnsPromise() { return delay(1, "returned promise"); }
  show("return promise is unwrapped", await returnsPromise());
  const timeout = (p, ms) => Promise.race([p, delay(ms).then(() => { throw new Error("timeout"); })]);
  show("timeout wins", await timeout(delay(50, "slow"), 5).catch(e => e.message));
  show("value wins", await timeout(delay(1, "fast"), 40));
  async function retry(fn, n) { for (let i = 1; ; i++) { try { return await fn(i); } catch (e) { if (i >= n) throw e; } } }
  show("retry", await retry(async (i) => { if (i < 3) throw new Error("fail " + i); return "succeeded on " + i; }, 5));
  show("retry exhausted", await retry(async (i) => { throw new Error("fail " + i); }, 2).catch(e => e.message));
  let concurrent = 0, maxConcurrent = 0;
  async function worker(id) { concurrent++; maxConcurrent = Math.max(maxConcurrent, concurrent); await delay(2); concurrent--; return id; }
  async function pool(ids, limit) {
    const out = [];
    let next = 0;
    async function run() { while (next < ids.length) { const i = next++; out[i] = await worker(ids[i]); } }
    await Promise.all(Array.from({ length: limit }, run));
    return out;
  }
  showJ("pool results", await pool([1, 2, 3, 4, 5, 6, 7], 3));
  show("pool max concurrency", maxConcurrent);
  show("async function name and type", asyncArrow.name + " " + Object.prototype.toString.call(returnsValue));
  return "main done";
}
main().then(v => show("main", v), e => show("main failed", e.message));
show("sync after main()", "first line");
