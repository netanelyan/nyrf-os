// Classes: private fields/methods, static blocks, extending built-ins (Error, Array, Map)
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

class Account {
  #balance = 0;
  #history = [];
  static #nextId = 1;
  id;
  constructor(initial) { this.id = Account.#nextId++; this.#deposit(initial); }
  #deposit(amount) { this.#balance += amount; this.#history.push("+" + amount); }
  #log(s) { this.#history.push(s); }
  deposit(a) { this.#deposit(a); return this; }
  withdraw(a) {
    if (a > this.#balance) { this.#log("denied " + a); return false; }
    this.#balance -= a;
    this.#log("-" + a);
    return true;
  }
  get balance() { return this.#balance; }
  get history() { return this.#history.join(" "); }
  static isAccount(o) { return #balance in o; }
  equals(other) { return this.#balance === other.#balance; }
}
const acct = new Account(100);
acct.deposit(50).deposit(25);
show("withdraw ok", acct.withdraw(30));
show("withdraw denied", acct.withdraw(1000));
show("balance", acct.balance);
show("history", acct.history);
showJ("private not in keys", Object.keys(acct));
showJ("private not in JSON", acct);
show("#x in obj", Account.isAccount(acct) + " " + Account.isAccount({}));
show("private access other instance", acct.equals(new Account(145)));
show("ids", acct.id + " " + new Account(0).id);
show("bracket access to '#balance' is a normal prop", acct["#balance"]);
try { acct.equals({}); } catch (e) { show("private access on wrong object", e.name); }

class WithStaticBlock {
  static config;
  static #hidden = "h";
  static {
    this.config = { ready: true, hidden: WithStaticBlock.#hidden };
  }
}
showJ("static block", WithStaticBlock.config);

class PrivateAccessor {
  #v = 1;
  get #double() { return this.#v * 2; }
  set #double(x) { this.#v = x / 2; }
  run() { this.#double = 20; return this.#double + ":" + this.#v; }
  static #sm() { return "private static method"; }
  static callIt() { return PrivateAccessor.#sm(); }
}
show("private accessors", new PrivateAccessor().run());
show("private static method", PrivateAccessor.callIt());

class Base { #secret = "base"; revealBase() { return this.#secret; } }
class Derived extends Base { #secret = "derived"; revealDerived() { return this.#secret; } }
const dv = new Derived();
show("private names are per-class", dv.revealBase() + " " + dv.revealDerived());

class ValidationError extends Error {
  constructor(field, message) {
    super(message);
    this.name = "ValidationError";
    this.field = field;
  }
}
class RequiredError extends ValidationError {
  constructor(field) { super(field, field + " is required"); this.name = "RequiredError"; }
}
try { throw new RequiredError("email"); } catch (e) {
  show("custom error name", e.name);
  show("custom error message", e.message);
  show("custom error field", e.field);
  show("instanceof RequiredError", e instanceof RequiredError);
  show("instanceof ValidationError", e instanceof ValidationError);
  show("instanceof Error", e instanceof Error);
  show("toString", e.toString());
  show("String(e)", String(e));
}
class DefaultNameError extends Error {}
const dne = new DefaultNameError("msg");
show("subclass without name override", dne.name + " " + dne.message + " " + (dne instanceof DefaultNameError));
class CauseError extends Error { constructor(msg, opts) { super(msg, opts); } }
show("error cause", new CauseError("outer", { cause: "inner" }).cause);

class Stack extends Array {
  peek() { return this[this.length - 1]; }
  get top() { return this.peek(); }
}
const st = new Stack();
st.push(1, 2, 3);
show("array subclass length", st.length);
show("array subclass peek", st.peek());
show("array subclass isArray", Array.isArray(st));
show("array subclass instanceof", (st instanceof Stack) + " " + (st instanceof Array));
st.length = 1;
show("array subclass truncate", st.length + " " + st.top);
st[4] = "x";
show("array subclass index grows length", st.length);
const mapped = st.map(x => x);
show("map returns subclass (species)", mapped instanceof Stack);
show("Stack.from", Stack.from([7, 8]).peek());
show("Stack.of", Stack.of(1, 2, 9).top);

class DefaultMap extends Map {
  constructor(def) { super(); this.def = def; }
  get(k) { return this.has(k) ? super.get(k) : this.def(); }
}
const dm = new DefaultMap(() => 0);
dm.set("a", 5);
show("Map subclass", dm.get("a") + " " + dm.get("b") + " " + dm.size);

class Observable {
  #listeners = new Map();
  on(evt, fn) { if (!this.#listeners.has(evt)) this.#listeners.set(evt, []); this.#listeners.get(evt).push(fn); return this; }
  emit(evt, ...args) { return (this.#listeners.get(evt) || []).map(fn => fn(...args)); }
}
const ob = new Observable();
ob.on("x", (a) => a * 2).on("x", (a) => a + 1);
show("private map field", J(ob.emit("x", 10)) + " " + J(ob.emit("none")));

class Lazy {
  #cache;
  get value() { return this.#cache ??= this.#compute(); }
  #computeCount = 0;
  #compute() { this.#computeCount++; return "computed"; }
  get count() { return this.#computeCount; }
}
const lz = new Lazy();
lz.value; lz.value;
show("lazy private caching", lz.value + " " + lz.count);
class Singleton {
  static #instance;
  static get() { return Singleton.#instance ??= new Singleton(); }
}
show("singleton", Singleton.get() === Singleton.get());
class FieldOrder {
  a = (FieldOrder.log.push("a"), 1);
  b = (FieldOrder.log.push("b"), this.a + 1);
  static log = [];
  constructor() { FieldOrder.log.push("ctor"); }
}
new FieldOrder();
show("field init order", FieldOrder.log.join(","));
class Parent { constructor() { this.order = ["parent ctor"]; } }
class Child extends Parent { field = this.order.push("child field"); constructor() { super(); this.order.push("child ctor"); } }
show("derived field init after super", new Child().order.join(" > "));
