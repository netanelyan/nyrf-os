// Async generators and for-await-of (kept separate: newer feature)
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const delay = (ms, v) => new Promise(r => setTimeout(() => r(v), ms));

async function* countdown(n) { while (n > 0) { await delay(1); yield n--; } return "liftoff"; }
async function* mapAsync(fn, it) { for await (const v of it) yield fn(v); }

async function main() {
  const seen = [];
  for await (const v of countdown(3)) seen.push(v);
  show("for await over async generator", seen.join(","));
  const it = countdown(2);
  show("manual next 1", JSON.stringify(await it.next()));
  show("manual next 2", JSON.stringify(await it.next()));
  show("manual next done", JSON.stringify(await it.next()));
  const mapped = [];
  for await (const v of mapAsync(x => x * 10, countdown(3))) mapped.push(v);
  show("async pipeline", mapped.join(","));
  const fromPromises = [];
  for await (const v of [delay(3, "a"), "b", Promise.resolve("c")]) fromPromises.push(v);
  show("for await over array of promises", fromPromises.join(""));
  const custom = {
    [Symbol.asyncIterator]() {
      let i = 0;
      return { next: () => Promise.resolve(i < 3 ? { value: i++, done: false } : { value: undefined, done: true }) };
    },
  };
  const customSeen = [];
  for await (const v of custom) customSeen.push(v);
  show("custom async iterable", customSeen.join(","));
  const early = countdown(10);
  const firstTwo = [];
  for await (const v of early) { firstTwo.push(v); if (firstTwo.length === 2) break; }
  show("break out of for await", firstTwo.join(","));
  show("generator closed after break", JSON.stringify(await early.next()));
  async function* failing() { yield 1; throw new Error("async gen failure"); }
  try { for await (const v of failing()) { } } catch (e) { show("error from async generator", e.message); }
  const ag = countdown(5);
  await ag.next();
  show("return() on async generator", JSON.stringify(await ag.return("stopped")));
  show("async generator toString tag", Object.prototype.toString.call(countdown(1)));
  return "done";
}
main().then(v => show("main", v));
