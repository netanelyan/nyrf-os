// Program: binary search tree with insert/delete/traversals, plus a trie and a graph BFS/DFS
class Node {
  constructor(key, value) { this.key = key; this.value = value; this.left = null; this.right = null; }
}
class BST {
  constructor(compare = (a, b) => (a < b ? -1 : a > b ? 1 : 0)) { this.root = null; this.size = 0; this.compare = compare; }
  insert(key, value = key) {
    const node = new Node(key, value);
    if (!this.root) { this.root = node; this.size++; return this; }
    let cur = this.root;
    for (;;) {
      const c = this.compare(key, cur.key);
      if (c === 0) { cur.value = value; return this; }
      const side = c < 0 ? "left" : "right";
      if (!cur[side]) { cur[side] = node; this.size++; return this; }
      cur = cur[side];
    }
  }
  find(key) { let cur = this.root; while (cur) { const c = this.compare(key, cur.key); if (c === 0) return cur.value; cur = c < 0 ? cur.left : cur.right; } return undefined; }
  has(key) { return this.find(key) !== undefined; }
  delete(key) {
    const del = (node, key) => {
      if (!node) return null;
      const c = this.compare(key, node.key);
      if (c < 0) { node.left = del(node.left, key); return node; }
      if (c > 0) { node.right = del(node.right, key); return node; }
      this.size--;
      if (!node.left) return node.right;
      if (!node.right) return node.left;
      let succ = node.right;
      while (succ.left) succ = succ.left;
      node.key = succ.key; node.value = succ.value;
      this.size++;
      node.right = del(node.right, succ.key);
      return node;
    };
    const before = this.size;
    this.root = del(this.root, key);
    return this.size < before;
  }
  *inorder(node = this.root) { if (node) { yield* this.inorder(node.left); yield node.key; yield* this.inorder(node.right); } }
  preorder() { const out = []; (function walk(n) { if (!n) return; out.push(n.key); walk(n.left); walk(n.right); })(this.root); return out; }
  postorder() { const out = []; (function walk(n) { if (!n) return; walk(n.left); walk(n.right); out.push(n.key); })(this.root); return out; }
  levelOrder() { const out = []; const q = this.root ? [this.root] : []; while (q.length) { const n = q.shift(); out.push(n.key); if (n.left) q.push(n.left); if (n.right) q.push(n.right); } return out; }
  height(n = this.root) { return n ? 1 + Math.max(this.height(n.left), this.height(n.right)) : 0; }
  min() { let n = this.root; while (n && n.left) n = n.left; return n?.key; }
  max() { let n = this.root; while (n && n.right) n = n.right; return n?.key; }
  [Symbol.iterator]() { return this.inorder(); }
  toString() { const s = (n) => n ? (n.left || n.right ? `(${s(n.left)} ${n.key} ${s(n.right)})` : String(n.key)) : "-"; return s(this.root); }
  static fromSorted(keys) {
    const t = new BST();
    const build = (lo, hi) => { if (lo > hi) return; const mid = (lo + hi) >> 1; t.insert(keys[mid]); build(lo, mid - 1); build(mid + 1, hi); };
    build(0, keys.length - 1);
    return t;
  }
}

const t = new BST();
[50, 30, 70, 20, 40, 60, 80, 35, 45, 65].forEach(k => t.insert(k));
console.log("size: " + t.size + " height: " + t.height());
console.log("inorder: " + [...t].join(" "));
console.log("preorder: " + t.preorder().join(" "));
console.log("postorder: " + t.postorder().join(" "));
console.log("level order: " + t.levelOrder().join(" "));
console.log("structure: " + t);
console.log("min/max: " + t.min() + "/" + t.max());
console.log("find 45: " + t.find(45) + ", find 99: " + t.find(99));
console.log("delete leaf 20: " + t.delete(20) + " -> " + t);
console.log("delete one-child 30 subtree root: " + t.delete(30) + " -> " + t);
console.log("delete root 50: " + t.delete(50) + " -> " + t);
console.log("delete missing: " + t.delete(1000) + " size=" + t.size);
console.log("inorder after deletes: " + [...t].join(" "));
const words = new BST();
"the quick brown fox jumps over the lazy dog".split(" ").forEach((w, i) => words.insert(w, i));
console.log("word tree inorder: " + [...words].join(","));
console.log("duplicate key keeps last value: " + words.find("the") + " size=" + words.size);
const desc = new BST((a, b) => b - a);
[5, 1, 9, 3, 7].forEach(k => desc.insert(k));
console.log("custom comparator: " + [...desc].join(","));
const degenerate = new BST();
for (let i = 1; i <= 200; i++) degenerate.insert(i);
console.log("degenerate height: " + degenerate.height());
const balanced = BST.fromSorted(Array.from({ length: 255 }, (_, i) => i + 1));
console.log("balanced height for 255 keys: " + balanced.height() + " sum=" + [...balanced].reduce((a, b) => a + b, 0));
console.log("balanced root and level 2: " + balanced.levelOrder().slice(0, 3).join(","));

class Trie {
  constructor() { this.root = { children: new Map(), end: false }; }
  insert(word) { let n = this.root; for (const ch of word) { if (!n.children.has(ch)) n.children.set(ch, { children: new Map(), end: false }); n = n.children.get(ch); } n.end = true; }
  withPrefix(prefix) {
    let n = this.root;
    for (const ch of prefix) { n = n.children.get(ch); if (!n) return []; }
    const out = [];
    (function walk(node, acc) { if (node.end) out.push(acc); for (const [ch, child] of [...node.children].sort((a, b) => (a[0] < b[0] ? -1 : 1))) walk(child, acc + ch); })(n, prefix);
    return out;
  }
}
const trie = new Trie();
["car", "card", "care", "cart", "cat", "dog", "do", "dot", "été"].forEach(w => trie.insert(w));
console.log("trie 'car': " + trie.withPrefix("car").join(","));
console.log("trie 'do': " + trie.withPrefix("do").join(","));
console.log("trie 'x': " + JSON.stringify(trie.withPrefix("x")));
console.log("trie unicode: " + trie.withPrefix("é").join(","));

const edges = [["A", "B"], ["A", "C"], ["B", "D"], ["C", "D"], ["D", "E"], ["E", "F"], ["C", "G"], ["G", "F"]];
const graph = new Map();
for (const [a, b] of edges) { (graph.get(a) ?? graph.set(a, []).get(a)).push(b); (graph.get(b) ?? graph.set(b, []).get(b)).push(a); }
function bfs(start, goal) {
  const prev = new Map([[start, null]]); const q = [start];
  while (q.length) { const n = q.shift(); if (n === goal) break; for (const m of graph.get(n)) if (!prev.has(m)) { prev.set(m, n); q.push(m); } }
  const path = []; for (let n = goal; n !== null; n = prev.get(n)) path.unshift(n);
  return path;
}
function dfs(start) { const seen = new Set(); (function visit(n) { seen.add(n); for (const m of graph.get(n)) if (!seen.has(m)) visit(m); })(start); return [...seen]; }
console.log("bfs A->F: " + bfs("A", "F").join("->"));
console.log("dfs from A: " + dfs("A").join(","));
function topo(deps) {
  const out = [], state = {};
  const visit = (n) => { if (state[n] === 2) return; if (state[n] === 1) throw new Error("cycle at " + n); state[n] = 1; (deps[n] || []).forEach(visit); state[n] = 2; out.push(n); };
  Object.keys(deps).forEach(visit);
  return out;
}
console.log("topological sort: " + topo({ app: ["lib", "util"], lib: ["util", "core"], util: ["core"], core: [] }).join(","));
try { topo({ a: ["b"], b: ["a"] }); } catch (e) { console.log("cycle detected: " + e.message); }
