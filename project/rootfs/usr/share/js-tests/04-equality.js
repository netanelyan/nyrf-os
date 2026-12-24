// Abstract (==) vs strict (===) equality, Object.is, truthiness
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }

show("null == undefined", null == undefined);
show("null === undefined", null === undefined);
show("null == 0", null == 0);
show("undefined == 0", undefined == 0);
show("null == false", null == false);
show("undefined == false", undefined == false);
show("null == ''", null == "");
show("'1' == 1", "1" == 1);
show("'1' === 1", "1" === 1);
show("0 == ''", 0 == "");
show("0 == '0'", 0 == "0");
show("'' == '0'", "" == "0");
show("false == '0'", false == "0");
show("false == 'false'", false == "false");
show("false == ''", false == "");
show("true == 1", true == 1);
show("true == 2", true == 2);
show("true == '1'", true == "1");
show("[] == ''", [] == "");
show("[] == 0", [] == 0);
show("[] == false", [] == false);
show("[0] == false", [0] == false);
show("[1] == 1", [1] == 1);
show("[1,2] == '1,2'", [1, 2] == "1,2");
show("[null] == ''", [null] == "");
show("![] == false", ![] == false);
show("[] == []", [] == []);
show("[] == ![]", [] == ![]);
show("NaN == NaN", NaN == NaN);
show("NaN != NaN", NaN != NaN);
show("NaN === NaN", NaN === NaN);
show("Object.is(NaN, NaN)", Object.is(NaN, NaN));
show("0 === -0", 0 === -0);
show("0 == -0", 0 == -0);
show("Object.is(0, -0)", Object.is(0, -0));
show("Object.is('a', 'a')", Object.is("a", "a"));
show("Object.is({}, {})", Object.is({}, {}));
show("({}) == '[object Object]'", ({}) == "[object Object]");
const same = {};
show("same ref ==", same == same);
show("same ref ===", same === same);
show("'abc' == new String('abc')", "abc" == new String("abc"));
show("'abc' === new String('abc')", "abc" === new String("abc"));
show("new String('a') == new String('a')", new String("a") == new String("a"));
show("5 == new Number(5)", 5 == new Number(5));
show("valueOf == 5", ({ valueOf: () => 5 }) == 5);
show("toString == 'x'", ({ toString: () => "x" }) == "x");
const sym = Symbol("s");
show("symbol == itself", sym == sym);
show("Symbol('s') == Symbol('s')", Symbol("s") == Symbol("s"));
show("'\\n' == 0", "\n" == 0);
show("' 1 ' == 1", " 1 " == 1);
show("'0x10' == 16", "0x10" == 16);
show("'1e1' == 10", "1e1" == 10);
show("1 != '1'", 1 != "1");
show("1 !== '1'", 1 !== "1");
show("undefined === undefined", undefined === undefined);
show("null === null", null === null);
show("Infinity == 'Infinity'", Infinity == "Infinity");

const items = [
  ["0", 0], ["-0", -0], ["''", ""], ["'0'", "0"], ["' '", " "], ["NaN", NaN],
  ["null", null], ["undefined", undefined], ["[]", []], ["{}", {}], ["'false'", "false"],
  ["-1", -1], ["Infinity", Infinity], ["new Boolean(false)", new Boolean(false)],
  ["function", function () {}], ["0.0", 0.0], ["'\\0'", "\0"]
];
for (const [label, v] of items) console.log("truthy " + label + ": " + !!v);

const table = [0, 1, "", "0", "1", null, undefined, true, false, NaN];
const names = ["0", "1", "''", "'0'", "'1'", "null", "undef", "true", "false", "NaN"];
for (let i = 0; i < table.length; i++) {
  let row = "";
  for (let j = 0; j < table.length; j++) row += table[i] == table[j] ? "1" : ".";
  console.log("== row " + names[i] + ": " + row);
}
