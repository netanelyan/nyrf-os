// Program: tokenizer + recursive-descent parser + evaluator for a tiny expression language
class Token {
  constructor(type, value, pos) { this.type = type; this.value = value; this.pos = pos; }
  toString() { return this.type + (this.value !== undefined ? "(" + this.value + ")" : ""); }
}

function tokenize(src) {
  const tokens = [];
  const re = /\s*(?:(\d+(?:\.\d+)?(?:e[+-]?\d+)?)|([A-Za-z_]\w*)|(\*\*|[-+*/%^(),=]))/gy;
  let m;
  re.lastIndex = 0;
  while (re.lastIndex < src.length) {
    const start = re.lastIndex;
    if (/^\s*$/.test(src.slice(start))) break;
    m = re.exec(src);
    if (!m) throw new SyntaxError("Unexpected character at " + start + ": '" + src.slice(start).trim()[0] + "'");
    if (m[1] !== undefined) tokens.push(new Token("num", parseFloat(m[1]), start));
    else if (m[2] !== undefined) tokens.push(new Token("id", m[2], start));
    else tokens.push(new Token("op", m[3], start));
  }
  tokens.push(new Token("eof", undefined, src.length));
  return tokens;
}

class Parser {
  constructor(tokens) { this.tokens = tokens; this.i = 0; }
  peek() { return this.tokens[this.i]; }
  next() { return this.tokens[this.i++]; }
  accept(value) { if (this.peek().type === "op" && this.peek().value === value) { this.i++; return true; } return false; }
  expect(value) { if (!this.accept(value)) throw new SyntaxError("Expected '" + value + "' but found " + this.peek()); }
  parseStatement() {
    const t = this.peek(), t2 = this.tokens[this.i + 1];
    if (t.type === "id" && t2.type === "op" && t2.value === "=") {
      this.i += 2;
      const node = { type: "assign", name: t.value, value: this.parseExpr() };
      this.end();
      return node;
    }
    const e = this.parseExpr();
    this.end();
    return e;
  }
  end() { if (this.peek().type !== "eof") throw new SyntaxError("Unexpected " + this.peek()); }
  parseExpr() {
    let left = this.parseTerm();
    for (;;) {
      if (this.accept("+")) left = { type: "bin", op: "+", left, right: this.parseTerm() };
      else if (this.accept("-")) left = { type: "bin", op: "-", left, right: this.parseTerm() };
      else return left;
    }
  }
  parseTerm() {
    let left = this.parseUnary();
    for (;;) {
      const t = this.peek();
      if (t.type === "op" && (t.value === "*" || t.value === "/" || t.value === "%")) { this.i++; left = { type: "bin", op: t.value, left, right: this.parseUnary() }; }
      else return left;
    }
  }
  parseUnary() {
    if (this.accept("-")) return { type: "neg", arg: this.parseUnary() };
    if (this.accept("+")) return this.parseUnary();
    return this.parsePower();
  }
  parsePower() {
    const base = this.parsePrimary();
    if (this.accept("^") || this.accept("**")) return { type: "bin", op: "^", left: base, right: this.parseUnary() };
    return base;
  }
  parsePrimary() {
    const t = this.next();
    if (t.type === "num") return { type: "num", value: t.value };
    if (t.type === "id") {
      if (this.accept("(")) {
        const args = [];
        if (!this.accept(")")) { do { args.push(this.parseExpr()); } while (this.accept(",")); this.expect(")"); }
        return { type: "call", name: t.value, args };
      }
      return { type: "var", name: t.value };
    }
    if (t.type === "op" && t.value === "(") { const e = this.parseExpr(); this.expect(")"); return e; }
    throw new SyntaxError("Unexpected " + t);
  }
}

const builtins = {
  max: (...a) => Math.max(...a), min: (...a) => Math.min(...a), abs: Math.abs,
  sqrt: Math.sqrt, floor: Math.floor, sum: (...a) => a.reduce((x, y) => x + y, 0),
  fact: (n) => { let r = 1; for (let i = 2; i <= n; i++) r *= i; return r; },
};

function evaluate(node, env) {
  switch (node.type) {
    case "num": return node.value;
    case "var":
      if (!(node.name in env)) throw new ReferenceError("Undefined variable " + node.name);
      return env[node.name];
    case "neg": return -evaluate(node.arg, env);
    case "assign": return (env[node.name] = evaluate(node.value, env));
    case "call": {
      const fn = builtins[node.name];
      if (!fn) throw new TypeError("Unknown function " + node.name);
      return fn(...node.args.map(a => evaluate(a, env)));
    }
    case "bin": {
      const l = evaluate(node.left, env), r = evaluate(node.right, env);
      switch (node.op) {
        case "+": return l + r;
        case "-": return l - r;
        case "*": return l * r;
        case "/": if (r === 0) throw new RangeError("Division by zero"); return l / r;
        case "%": return l % r;
        case "^": return l ** r;
      }
    }
  }
  throw new Error("bad node " + node.type);
}

function toLisp(node) {
  switch (node.type) {
    case "num": return String(node.value);
    case "var": return node.name;
    case "neg": return "(neg " + toLisp(node.arg) + ")";
    case "assign": return "(set " + node.name + " " + toLisp(node.value) + ")";
    case "call": return "(" + node.name + (node.args.length ? " " + node.args.map(toLisp).join(" ") : "") + ")";
    case "bin": return "(" + node.op + " " + toLisp(node.left) + " " + toLisp(node.right) + ")";
  }
}

console.log("tokens: " + tokenize("x = 3.5 * (y + 2) ** 2").map(String).join(" "));
const env = { pi: 3 };
const programs = [
  "1 + 2 * 3", "(1 + 2) * 3", "10 / 4", "2 ^ 3 ^ 2", "-2 ^ 2", "2 ** -1", "7 % 3 + 0.5",
  "x = 5", "y = x * 2 + 1", "x * y - pi", "max(1, x, y, 3)", "min()", "sum(1, 2, 3, 4)",
  "sqrt(16) + abs(-3)", "fact(10)", "fact(20)", "floor(10 / 3)", "1e3 + 2.5e-1", "--3", "+-+4",
  "((((1))))", "1 - 2 - 3", "2 * 3 % 4", "x = x + 1", "x",
  "1 +", "(1 + 2", "1 / 0", "unknown + 1", "nofn(1)", "3 $ 4", "1 2", "max(1,)",
];
for (const src of programs) {
  try {
    const ast = new Parser(tokenize(src)).parseStatement();
    console.log(JSON.stringify(src) + " => " + toLisp(ast) + " = " + evaluate(ast, env));
  } catch (e) {
    console.log(JSON.stringify(src) + " => " + e.name + ": " + e.message);
  }
}
console.log("env: " + JSON.stringify(env));
