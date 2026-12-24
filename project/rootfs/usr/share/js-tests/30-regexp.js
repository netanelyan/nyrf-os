// RegExp: construction, flags, exec/test, groups, quantifiers, classes, anchors, assertions
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const J = (v) => JSON.stringify(v);
function showJ(label, v) { console.log(label + ": " + JSON.stringify(v)); }
const m = (re, s) => { const r = re.exec(s); return r === null ? "null" : J(Array.from(r)) + "@" + r.index; };

const re1 = /ab+c/gi;
show("source", re1.source);
show("flags", re1.flags);
show("global/ignoreCase/multiline", re1.global + " " + re1.ignoreCase + " " + re1.multiline);
show("dotAll/sticky/unicode", /x/s.dotAll + " " + /x/y.sticky + " " + /x/u.unicode);
show("flags sorted", new RegExp("x", "ygmsi").flags);
show("constructor from string", new RegExp("a\\d+", "g").source);
show("constructor from regexp", new RegExp(/abc/g).flags + " " + new RegExp(/abc/g, "i").flags);
show("toString", String(/a\/b/g));
show("empty regexp source", new RegExp("").source);
show("escaped slash source", new RegExp("a/b").source);
try { new RegExp("("); } catch (e) { show("invalid pattern", e.name); }
try { new RegExp("a", "gg"); } catch (e) { show("invalid flags", e.name); }

show("test", /\d+/.test("abc123") + " " + /\d+/.test("abc"));
show("exec captures", m(/(\w+)@(\w+)\.com/, "mail: joe@site.com!"));
show("exec no match", m(/z/, "abc"));
showJ("exec optional group undefined", Array.from(/a(b)?c/.exec("ac")));
const g = /o/g;
const idx = [];
let r;
while ((r = g.exec("foo boo")) !== null) idx.push(r.index + ":" + g.lastIndex);
show("global exec loop", idx.join(" "));
show("lastIndex reset after fail", g.lastIndex);
const gt = /a/g;
show("global test advances lastIndex", gt.test("aa") + "," + gt.lastIndex + " " + gt.test("aa") + "," + gt.lastIndex + " " + gt.test("aa") + "," + gt.lastIndex);
const sticky = /foo/y;
sticky.lastIndex = 3;
show("sticky at lastIndex", sticky.test("barfoo") + " " + sticky.lastIndex);
sticky.lastIndex = 1;
show("sticky not at lastIndex", sticky.test("barfoo"));

const named = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/.exec("date: 2024-03-15");
show("named groups", named.groups.year + "/" + named.groups.month + "/" + named.groups.day);
show("named groups also numbered", named[1] + " " + named.length);
show("groups undefined without names", /(\d)/.exec("1").groups);
showJ("non-capturing", Array.from(/(?:ab)+(c)/.exec("ababc")));
showJ("alternation", "cat dog bird".match(/dog|cat|fish/g));
show("alternation leftmost wins", /a|ab/.exec("ab")[0]);
show("quantifier *", "aaa".match(/a*/)[0]);
show("quantifier + lazy", "aaa".match(/a+?/)[0]);
showJ("quantifier ?", "color colour".match(/colou?r/g));
showJ("quantifier {n}", "12345".match(/\d{2}/g));
show("quantifier {n,}", "aaaaa".match(/a{3,}/)[0]);
showJ("quantifier {n,m}", "aaaaaaa".match(/a{2,3}/g));
show("greedy vs lazy", "<b>x</b><i>y</i>".match(/<.+>/)[0] + " | " + "<b>x</b><i>y</i>".match(/<.+?>/)[0]);
show("lazy {n,m}?", "aaaa".match(/a{2,3}?/)[0]);
showJ("char class range", "a1-B2_c3".match(/[a-z0-9]/g));
showJ("negated class", "a1-B2_c3".match(/[^a-z0-9]/g));
showJ("class with special chars", "a.b*c+d".match(/[.*+]/g));
showJ("\\d \\w \\s", "a1 _\t".match(/\d|\w|\s/g));
show("\\D \\W \\S", J("a1 _-".match(/\D/g)) + " " + J("a1 _-".match(/\W/g)) + " " + "a1 _-".match(/\S/g).length);
showJ("\\b word boundary", "cat concat cats".match(/\bcat\b/g));
showJ("\\B non-boundary", "cat concat".match(/\Bcat/g));
show("escapes", /\./.test("a.b") + " " + /\./.test("ab") + " " + /\$\^\(\)\[\]\{\}\|\\/.test("$^()[]{}|\\"));
showJ("^ $ without m", "line1\nline2".match(/^line\d$/g));
showJ("^ $ with m", "line1\nline2".match(/^line\d$/gm));
show("dot excludes newline", /a.b/.test("a\nb") + " " + /a.b/s.test("a\nb"));
show("dot matches CR?", /a.b/.test("a\rb") + " " + /a.b/.test("a b"));
show("backreference", /(\w)\1/.exec("abccd")[0]);
showJ("backreference words", "hello hello world world x".match(/\b(\w+) \1\b/g));
show("named backreference", /(?<q>['"]).*?\k<q>/.exec(`say "hi" 'x'`)[0]);
showJ("lookahead", "price: 100USD 200EUR".match(/\d+(?=USD)/g));
showJ("negative lookahead", "100USD 200EUR".match(/\d+(?!USD|\d)/g));
showJ("lookbehind", "$10 €20 $30".match(/(?<=\$)\d+/g));
showJ("negative lookbehind", "$10 €20 $30".match(/(?<!\$)\b\d+/g));
show("case insensitive", /hello/i.test("HeLLo") + " " + J("AbC".match(/[a-c]/gi)));
show("unicode escape in pattern", /A\x42/.test("AB"));
show("unicode flag code point", /^.$/u.test("😀") + " " + /^.$/.test("😀"));
show("\\u{} with u flag", /\u{1F600}/u.test("😀"));
show("match without g", J(Array.from("a1b2".match(/(\w)(\d)/))) + " index=" + "a1b2".match(/(\w)(\d)/).index);
showJ("match with g", "a1b2".match(/(\w)(\d)/g));
show("match no result", "abc".match(/z/g));
showJ("matchAll", [..."a1b2c3".matchAll(/(\w)(\d)/g)].map(x => x[1] + x[2] + "@" + x.index));
show("matchAll named", [..."k1=v1;k2=v2".matchAll(/(?<k>\w+)=(?<v>\w+)/g)].map(x => x.groups.k + ":" + x.groups.v).join(","));
try { "x".matchAll(/x/); } catch (e) { show("matchAll non-global", e.name); }
show("search", "hello world".search(/o\s/) + " " + "abc".search(/z/));
showJ("split with captures", "a1b2c".split(/(\d)/));
showJ("split with regexp limit", "a, b,c ,d".split(/\s*,\s*/, 3));
showJ("split empty regexp", "abc".split(/(?:)/));
show("lastIndex property writable", (() => { const x = /a/g; x.lastIndex = 5; return x.lastIndex; })());
show("regexp instanceof", (/x/ instanceof RegExp) + " " + typeof /x/);
show("RegExp toString tag", Object.prototype.toString.call(/x/));
showJ("complex email", ["a@b.co", "bad@", "x.y+z@sub.domain.org", "@no.com"].map(s => /^[\w.+-]+@[\w-]+(\.[\w-]+)+$/.test(s)));
show("catastrophic-free nested", /^(a|b)*c$/.test("ababababababababababc"));
showJ("empty alternative", "ab".match(/a(|b)/));
show("class with escapes", J("a-b]c\\d".match(/[\]\\-]/g)));
show("dollar in class", /[$]/.test("$"));
show("hex range", /^[\x41-\x5A]+$/.test("HELLO") + " " + /^[\x41-\x5A]+$/.test("Hello"));
showJ("multiline anchors with \\r\\n", "a\r\nb".match(/^\w$/gm));
