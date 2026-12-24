// Program: an EventEmitter implementation with once/off/wildcards/priorities, plus a small store on top
class EventEmitter {
  #handlers = new Map();
  #maxListeners = 10;
  on(event, fn, { priority = 0, once = false } = {}) {
    if (typeof fn !== "function") throw new TypeError("listener must be a function");
    const list = this.#handlers.get(event) ?? [];
    list.push({ fn, priority, once, seq: list.length });
    list.sort((a, b) => b.priority - a.priority || a.seq - b.seq);
    this.#handlers.set(event, list);
    if (list.length > this.#maxListeners) this.warnings = (this.warnings || 0) + 1;
    return () => this.off(event, fn);
  }
  once(event, fn, opts = {}) { return this.on(event, fn, { ...opts, once: true }); }
  off(event, fn) {
    const list = this.#handlers.get(event);
    if (!list) return false;
    const i = list.findIndex(h => h.fn === fn);
    if (i < 0) return false;
    list.splice(i, 1);
    if (!list.length) this.#handlers.delete(event);
    return true;
  }
  emit(event, ...args) {
    const direct = this.#handlers.get(event) ?? [];
    const wild = event !== "*" ? (this.#handlers.get("*") ?? []) : [];
    const all = [...direct.map(h => [h, args]), ...wild.map(h => [h, [event, ...args]])];
    for (const [h, a] of all) {
      if (h.once) this.off(h === wild.find(w => w === h) ? "*" : event, h.fn);
      try { h.fn.apply(this, a); }
      catch (e) { if (event !== "error") this.emit("error", e, event); else throw e; }
    }
    return all.length > 0;
  }
  listenerCount(event) { return (this.#handlers.get(event) ?? []).length; }
  eventNames() { return [...this.#handlers.keys()]; }
  setMaxListeners(n) { this.#maxListeners = n; return this; }
}

const log = [];
const ee = new EventEmitter();
ee.on("greet", (name) => log.push("hello " + name));
ee.on("greet", (name) => log.push("high priority " + name), { priority: 5 });
ee.once("greet", (name) => log.push("once " + name));
ee.on("greet", function () { log.push("this is emitter: " + (this === ee)); });
console.log("emit returns: " + ee.emit("greet", "Ann"));
console.log("first emit: " + log.join(" | "));
log.length = 0;
ee.emit("greet", "Bob");
console.log("second emit (once removed): " + log.join(" | "));
console.log("listener count: " + ee.listenerCount("greet"));
console.log("emit with no listeners: " + ee.emit("nothing"));

log.length = 0;
const unsubscribe = ee.on("tick", (n) => log.push("tick " + n));
ee.emit("tick", 1);
unsubscribe();
ee.emit("tick", 2);
console.log("unsubscribe: " + log.join(",") + " names=" + ee.eventNames().join(","));

log.length = 0;
ee.on("*", (event, ...args) => log.push("* saw " + event + "(" + args.join(",") + ")"));
ee.emit("custom", 1, 2);
ee.emit("greet", "Cy");
console.log("wildcard: " + log.join(" | "));

log.length = 0;
ee.on("error", (err, from) => log.push("error handled: " + err.message + " from " + from));
ee.on("risky", () => { throw new Error("listener failed"); });
ee.on("risky", () => log.push("next listener still runs"));
ee.emit("risky");
console.log("errors routed: " + log.join(" | "));
try { ee.on("x", "not a function"); } catch (e) { console.log("bad listener: " + e.name); }
const noisy = new EventEmitter().setMaxListeners(2);
for (let i = 0; i < 4; i++) noisy.on("e", () => {});
console.log("max listener warnings: " + noisy.warnings);

class Store extends EventEmitter {
  #state;
  #reducers;
  constructor(reducers, initial) { super(); this.#reducers = reducers; this.#state = initial; }
  get state() { return this.#state; }
  dispatch(action) {
    const reducer = this.#reducers[action.type];
    if (!reducer) { this.emit("unknown", action.type); return; }
    const prev = this.#state;
    this.#state = reducer(prev, action.payload);
    this.emit("change", this.#state, prev, action.type);
  }
}
const store = new Store({
  add: (s, item) => ({ ...s, items: [...s.items, item] }),
  remove: (s, item) => ({ ...s, items: s.items.filter(i => i !== item) }),
  rename: (s, name) => ({ ...s, name }),
}, { name: "list", items: [] });
const changes = [];
store.on("change", (next, prev, type) => changes.push(`${type}: ${prev.items.length}->${next.items.length}`));
store.on("unknown", (t) => changes.push("unknown action " + t));
store.dispatch({ type: "add", payload: "milk" });
store.dispatch({ type: "add", payload: "eggs" });
store.dispatch({ type: "add", payload: "bread" });
store.dispatch({ type: "remove", payload: "eggs" });
store.dispatch({ type: "rename", payload: "groceries" });
store.dispatch({ type: "explode" });
console.log("store changes: " + changes.join("; "));
console.log("store state: " + JSON.stringify(store.state));
const order = [];
const chainEm = new EventEmitter();
chainEm.on("a", () => { order.push("a1"); chainEm.emit("b"); order.push("a1-end"); });
chainEm.on("b", () => order.push("b1"));
chainEm.on("a", () => order.push("a2"));
chainEm.emit("a");
console.log("nested emit order: " + order.join(","));
