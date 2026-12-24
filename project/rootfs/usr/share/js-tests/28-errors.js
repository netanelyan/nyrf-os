// Errors: try/catch/finally semantics, built-in error types, custom errors, engine-thrown errors
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }

function finallyOverridesReturn() { try { return "try"; } finally { return "finally"; } }
show("finally overrides return", finallyOverridesReturn());
function finallyOverridesThrow() { try { throw new Error("lost"); } finally { return "finally wins"; } }
show("finally overrides throw", finallyOverridesThrow());
function finallyRunsAfterReturn() { const log = []; function f() { try { log.push("try"); return "ret"; } finally { log.push("finally"); } } const r = f(); return r + " " + log.join(","); }
show("finally after return", finallyRunsAfterReturn());
function returnValueCaptured() { let x = 1; try { return x; } finally { x = 2; } }
show("return value captured before finally", returnValueCaptured());
const order = [];
try {
  try { order.push("inner try"); throw new Error("inner"); }
  catch (e) { order.push("inner catch " + e.message); throw new Error("rethrown"); }
  finally { order.push("inner finally"); }
} catch (e) { order.push("outer catch " + e.message); }
finally { order.push("outer finally"); }
show("nested try order", order.join(" | "));
function loopFinally() { const r = []; for (let i = 0; i < 3; i++) { try { if (i === 1) continue; r.push(i); } finally { r.push("f" + i); } } return r.join(","); }
show("finally with continue", loopFinally());
function breakFinally() { const r = []; while (true) { try { break; } finally { r.push("finally on break"); } } return r.join(""); }
show("finally with break", breakFinally());
try { throw new Error("x"); } catch { show("catch without binding", "ok"); }
show("catch param scope", (() => { const e = "outer"; try { throw "inner"; } catch (e) { } return e; })());

const types = [Error, TypeError, RangeError, SyntaxError, ReferenceError, EvalError, URIError];
for (const T of types) {
  const err = new T("msg");
  console.log(T.name + ": name=" + err.name + " message=" + err.message + " toString=" + err.toString() + " instanceof Error=" + (err instanceof Error) + " own=" + (err instanceof T));
}
const agg = new AggregateError([new Error("a"), new TypeError("b")], "multiple");
show("AggregateError", agg.name + " " + agg.message + " " + agg.errors.length + " " + (agg instanceof Error));
show("Error without new", Error("no new").message + " " + (Error("x") instanceof Error));
show("TypeError without new", TypeError("t").name);
show("empty message", JSON.stringify(new Error().message) + " " + new Error().toString());
show("message coerced", new Error(42).message + " " + typeof new Error(42).message);
show("error toString with empty name", (() => { const e = new Error("m"); e.name = ""; return e.toString(); })());
show("error toString custom name", (() => { const e = new Error("m"); e.name = "Custom"; return String(e); })());
show("Error.prototype.toString on plain object", Error.prototype.toString.call({ name: "N", message: "M" }));
show("message is own, name inherited", Object.hasOwn(new Error("m"), "message") + " " + Object.hasOwn(new Error("m"), "name"));
show("error cause", new Error("outer", { cause: new Error("root") }).cause.message);
show("no cause property by default", "cause" in new Error("x"));
show("TypeError prototype chain", Object.getPrototypeOf(TypeError.prototype) === Error.prototype);
show("Object.prototype.toString", Object.prototype.toString.call(new RangeError()));

class HttpError extends Error {
  constructor(status, msg) { super(msg); this.name = "HttpError"; this.status = status; }
  get isClient() { return this.status >= 400 && this.status < 500; }
}
class NotFound extends HttpError { constructor(what) { super(404, what + " not found"); this.name = "NotFound"; } }
try { throw new NotFound("page"); } catch (e) {
  show("custom error", e.name + " " + e.status + " " + e.message + " client=" + e.isClient);
  show("custom chain", (e instanceof NotFound) + " " + (e instanceof HttpError) + " " + (e instanceof Error) + " " + (e instanceof TypeError));
}
function LegacyError(msg) { this.message = msg; }
LegacyError.prototype = Object.create(Error.prototype);
LegacyError.prototype.name = "LegacyError";
LegacyError.prototype.constructor = LegacyError;
show("ES5-style error", String(new LegacyError("old style")) + " " + (new LegacyError("") instanceof Error));

for (const v of ["string", 42, null, undefined, { code: 1 }, [1, 2], true]) {
  try { throw v; } catch (e) { console.log("thrown " + typeof e + ": " + JSON.stringify(e === undefined ? "undefined" : e)); }
}

function expectError(label, fn) {
  try { fn(); show(label, "no error"); } catch (e) { show(label, e.name + " instanceof=" + (e instanceof Error)); }
}
expectError("null property", () => null.x);
expectError("undefined property", () => { let u; return u.y; });
expectError("set property of null", () => { const n = null; n.x = 1; });
expectError("call undefined", () => undefined());
expectError("call non-function property", () => ({}).notAFunction());
expectError("call number", () => { const n = 5; n(); });
expectError("undeclared variable", () => notDeclaredAnywhere);
expectError("new on arrow", () => new (() => {})());
expectError("new on non-constructor", () => new Math.max());
expectError("invalid array length", () => new Array(-1));
expectError("invalid array length 2^32", () => { const a = []; a.length = 2 ** 32; });
expectError("JSON.parse bad", () => JSON.parse("{bad json}"));
expectError("JSON.parse trailing comma", () => JSON.parse("[1, 2,]"));
expectError("JSON.parse empty", () => JSON.parse(""));
expectError("toFixed range", () => (1).toFixed(-1));
expectError("repeat infinity", () => "x".repeat(Infinity));
expectError("BigInt-free symbol to number", () => +Symbol("s"));
expectError("symbol to string implicit", () => "" + Symbol("s"));
expectError("in on primitive", () => "a" in "abc");
expectError("instanceof non-callable", () => ({}) instanceof {});
expectError("const assignment", () => { const c = 1; c = 2; });
expectError("TDZ", () => { tdz; let tdz = 1; });
expectError("decodeURIComponent malformed", () => decodeURIComponent("%"));
expectError("new Function syntax", () => new Function("return )("));
expectError("indirect eval syntax", () => (0, eval)("1 +"));
expectError("Object.defineProperty on primitive", () => Object.defineProperty(1, "x", {}));
expectError("frozen strict write", () => { "use strict"; Object.freeze({ a: 1 }).a = 2; });
expectError("cyclic JSON.stringify", () => { const o = {}; o.self = o; JSON.stringify(o); });
expectError("reduce empty", () => [].reduce((a, b) => a));
expectError("class call without new", () => { class K {} K(); });
expectError("this before super()", () => { class A {} class B extends A { constructor() { this.x = 1; super(); } } new B(); });
expectError("Symbol constructor with new", () => new Symbol());
expectError("Map without new", () => Map());
expectError("getter throws", () => ({ get g() { throw new RangeError("from getter"); } }).g);
show("indirect eval works", (0, eval)("1 + 2"));
show("error in finally replaces", (() => { try { try { throw new Error("first"); } finally { throw new Error("second"); } } catch (e) { return e.message; } })());
show("throw in catch goes to finally first", (() => { const r = []; try { try { throw 1; } catch (e) { r.push("catch"); throw 2; } finally { r.push("finally"); } } catch (e) { r.push("outer " + e); } return r.join(","); })());
