// Classes: constructors, methods, accessors, static, fields, inheritance, super
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }

class Point {
  constructor(x, y) { this.x = x; this.y = y; }
  add(o) { return new Point(this.x + o.x, this.y + o.y); }
  get length() { return Math.sqrt(this.x * this.x + this.y * this.y); }
  set coords([x, y]) { this.x = x; this.y = y; }
  toString() { return "(" + this.x + ", " + this.y + ")"; }
  static origin() { return new Point(0, 0); }
  static dimensions = 2;
}
const p = new Point(3, 4);
showJ("instance JSON", p);
show("method", String(p.add(new Point(1, 1))));
show("getter", p.length);
p.coords = [6, 8];
show("setter", p.toString());
show("static method", String(Point.origin()));
show("static field", Point.dimensions);
show("static not on instance", p.dimensions);
show("typeof class", typeof Point);
show("class name", Point.name);
showJ("methods non-enumerable", Object.keys(Point.prototype));
showJ("own props", Object.keys(p));
show("instanceof", p instanceof Point);
show("constructor", p.constructor === Point);
show("method on prototype", Object.getPrototypeOf(p).add === Point.prototype.add);
show("template uses toString", `${p}`);
show("concat uses toString", "P=" + p);
try { Point(1, 2); } catch (e) { show("call class without new", e.name); }
show("class declarations in TDZ", (() => { try { new Later(); } catch (e) { return e.name; } class Later {} })());

class Counter {
  count = 0;
  step = 1;
  label = "c" + this.step;
  increment = () => { this.count += this.step; return this.count; };
  static instances = 0;
  constructor(step) { if (step) this.step = step; Counter.instances++; }
}
const c1 = new Counter();
const c2 = new Counter(5);
const inc = c2.increment;
inc(); inc();
show("instance field defaults", c1.count + " " + c1.step + " " + c1.label);
show("arrow field captures this", c2.count);
show("field initialized before ctor body", c2.label);
show("static counter", Counter.instances);
showJ("fields are own properties", Object.keys(c1));

class Animal {
  constructor(name) { this.name = name; }
  speak() { return this.name + " makes a noise"; }
  get kind() { return "animal"; }
  static create(name) { return new this(name); }
  describe() { return this.constructor.name + ":" + this.name; }
}
class Dog extends Animal {
  constructor(name, breed) { super(name); this.breed = breed; }
  speak() { return super.speak() + " (woof)"; }
  get kind() { return "dog/" + super.kind; }
  static create(name) { const d = super.create(name); d.breed = "mutt"; return d; }
}
class Puppy extends Dog {
  speak() { return super.speak() + " (yip)"; }
}
const d = new Dog("Rex", "lab");
show("super method", d.speak());
show("super getter", d.kind);
showJ("super in static", Dog.create("Fido"));
show("static create via this", Dog.create("X") instanceof Dog);
show("three-level chain", new Puppy("Bit", "pug").speak());
showJ("inherited ctor", new Puppy("Tiny", "chi"));
show("constructor.name via inherited method", new Puppy("P", "b").describe());
show("instanceof chain", (new Puppy("a") instanceof Animal) + " " + (d instanceof Puppy));
show("prototype chain", Object.getPrototypeOf(Puppy.prototype) === Dog.prototype);
show("static inheritance", Object.getPrototypeOf(Puppy) === Dog);
show("default derived ctor passes args", new Puppy("Arg", "breed").breed);

class NoSuper extends Animal { constructor() { } }
try { new NoSuper(); } catch (e) { show("derived ctor without super", e.name); }
class ThisBeforeSuper extends Animal { constructor() { this.x = 1; super("x"); } }
try { new ThisBeforeSuper(); } catch (e) { show("this before super", e.name); }
class ReturnsObj extends Animal { constructor() { super("r"); return { custom: true }; } }
showJ("derived ctor returning object", new ReturnsObj());

const Expr = class Named { who() { return Named.name; } };
show("class expression name", Expr.name + " " + new Expr().who());
const Anon = class {};
show("anonymous class expression inferred name", Anon.name);
function mixin(Base) { return class extends Base { mixed() { return "mixed:" + this.name; } }; }
class Mixed extends mixin(Animal) {}
show("mixin", new Mixed("M").mixed() + " " + new Mixed("M").speak());
class ExtendsNull extends Object {}
show("extends Object", new ExtendsNull() instanceof Object);

class Money {
  constructor(cents) { this.cents = cents; }
  valueOf() { return this.cents; }
  toString() { return "$" + (this.cents / 100).toFixed(2); }
}
const m1 = new Money(150), m2 = new Money(275);
show("valueOf in arithmetic", m1 + m2);
show("valueOf in comparison", m1 < m2);
show("toString in template", `${m1}`);
show("String()", String(m2));
show("concat with string uses valueOf", "" + m1);
show("sort by valueOf", [m2, m1].sort((a, b) => a - b).map(String).join(" "));

class Temp {
  static #count = 0;
  static from(c) { Temp.#count++; return new Temp(c); }
  static get count() { return Temp.#count; }
  constructor(c) { this.c = c; }
  get f() { return this.c * 9 / 5 + 32; }
  set f(v) { this.c = (v - 32) * 5 / 9; }
}
const t = Temp.from(100);
show("getter computed", t.f);
t.f = 32;
show("setter computed", t.c);
Temp.from(1);
show("static private counter", Temp.count);
class Shape { area() { return 0; } toString() { return this.constructor.name + "(" + this.area().toFixed(2) + ")"; } }
class Rect extends Shape { constructor(w, h) { super(); this.w = w; this.h = h; } area() { return this.w * this.h; } }
class Square extends Rect { constructor(s) { super(s, s); } }
class Circle extends Shape { constructor(r) { super(); this.r = r; } area() { return Math.PI * this.r * this.r; } }
show("polymorphism", [new Rect(2, 3), new Square(4), new Circle(1), new Shape()].map(String).join(" "));
show("total area", [new Rect(2, 3), new Square(4)].reduce((s, x) => s + x.area(), 0));
class Accessors { static #secret = 1; get computed() { return "get"; } static get staticGet() { return "sget"; } ["dyn" + 1]() { return "dynamic method"; } }
show("computed method name", new Accessors().dyn1());
show("static getter", Accessors.staticGet);
show("class body is strict", (() => { class S { m() { return this; } } const m = new S().m; return m() === undefined; })());
