// Number to string: shortest round-trip, toString(radix), toFixed, toPrecision, toExponential
const nums = [
  0, 1, -1, 100, 0.1, 0.2, 0.3, 1 / 3, 2 / 3, 10 / 3, 1e21, 1e20, 1e-7, 1e-6, 1.5e-7,
  123456789012345680000, 12345678901234567890, 5e-324, 1.7976931348623157e308, -1.5e-10,
  1e100, 1.5, -0.5, 123.456, 0.000001234, 0.0000001234, 123e-20, 2 ** 31, 2 ** 32, 2 ** 53,
  2 ** 64, 2 ** -10, 4.35, 1.1 * 3, 100 / 3, 5e-7, 9.999999999999999e20, 98765.4321,
  1e300 * 10, 255 / 256, 0.5 ** 20, 1e15 + 0.3, 123456789.123456789, 0.1 + 0.7, 4.0,
  -1e-7, 1e21 - 1e5, 2.2250738585072014e-308, 1 / 7, 3.14159, 6.02214076e23, 1e-300 * 1e-300
];
for (let i = 0; i < nums.length; i++) console.log("num[" + i + "] = " + String(nums[i]));
console.log("template " + `${0.1 * 3}|${-0}|${1e21}`);
console.log("concat " + (1e-7 + ""));
console.log("round trip all: " + nums.every(n => Number(String(n)) === n || Number.isNaN(n)));

function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }

show("(255).toString(16)", (255).toString(16));
show("(255).toString(2)", (255).toString(2));
show("(255).toString(8)", (255).toString(8));
show("(-255).toString(36)", (-255).toString(36));
show("(35).toString(36)", (35).toString(36));
show("(0).toString(2)", (0).toString(2));
show("(0.5).toString(2)", (0.5).toString(2));
show("(3.75).toString(2)", (3.75).toString(2));
show("(0.25).toString(16)", (0.25).toString(16));
show("(1e21).toString(16)", (1e21).toString(16));
show("(2**53).toString(2).length", (2 ** 53).toString(2).length);
show("(123).toString(10)", (123).toString(10));
try { (1).toString(1); } catch (e) { show("toString(1) error", e.name); }
try { (1).toString(37); } catch (e) { show("toString(37) error", e.name); }

show("(1.005).toFixed(2)", (1.005).toFixed(2));
show("(123.456).toFixed(1)", (123.456).toFixed(1));
show("(123.456).toFixed(0)", (123.456).toFixed(0));
show("(123.456).toFixed(10)", (123.456).toFixed(10));
show("(0).toFixed(2)", (0).toFixed(2));
show("(1.45).toFixed(1)", (1.45).toFixed(1));
show("(1.55).toFixed(1)", (1.55).toFixed(1));
show("(2.5).toFixed(0)", (2.5).toFixed(0));
show("(-2.5).toFixed(0)", (-2.5).toFixed(0));
show("(0.5).toFixed(0)", (0.5).toFixed(0));
show("(1e21).toFixed(2)", (1e21).toFixed(2));
show("(1e20).toFixed(2)", (1e20).toFixed(2));
show("(0.000001).toFixed(7)", (0.000001).toFixed(7));
show("(-1.5e-10).toFixed(3)", (-1.5e-10).toFixed(3));
show("(1.23e-10).toFixed(20)", (1.23e-10).toFixed(20));
show("(10.235).toFixed(2)", (10.235).toFixed(2));
show("(99.995).toFixed(2)", (99.995).toFixed(2));
show("(-0).toFixed(1)", (-0).toFixed(1));
show("(12345.6789).toFixed()", (12345.6789).toFixed());
show("(0.1).toFixed(20)", (0.1).toFixed(20));
try { (1).toFixed(101); } catch (e) { show("toFixed(101) error", e.name); }

show("(123.456).toPrecision(4)", (123.456).toPrecision(4));
show("(0.00012345).toPrecision(2)", (0.00012345).toPrecision(2));
show("(123456).toPrecision(2)", (123456).toPrecision(2));
show("(1).toPrecision(5)", (1).toPrecision(5));
show("(1e21).toPrecision(3)", (1e21).toPrecision(3));
show("(99.99).toPrecision(3)", (99.99).toPrecision(3));
show("(0).toPrecision(3)", (0).toPrecision(3));
show("(1e-7).toPrecision(3)", (1e-7).toPrecision(3));
show("(123.456).toPrecision()", (123.456).toPrecision());
show("(5e-7).toPrecision(1)", (5e-7).toPrecision(1));
show("(0.000001).toPrecision(2)", (0.000001).toPrecision(2));
show("(-1234.5).toPrecision(6)", (-1234.5).toPrecision(6));
show("(123456).toPrecision(6)", (123456).toPrecision(6));
show("(123456).toPrecision(21)", (123456).toPrecision(21));

show("(123456).toExponential(2)", (123456).toExponential(2));
show("(0.00015).toExponential(1)", (0.00015).toExponential(1));
show("(0).toExponential()", (0).toExponential());
show("(0).toExponential(2)", (0).toExponential(2));
show("(1.5).toExponential()", (1.5).toExponential());
show("(12345).toExponential()", (12345).toExponential());
show("(-0.001).toExponential(3)", (-0.001).toExponential(3));
show("(1e21).toExponential()", (1e21).toExponential());
show("(5e-324).toExponential()", (5e-324).toExponential());
show("(1.7976931348623157e308).toExponential(5)", (1.7976931348623157e308).toExponential(5));
show("(255).toExponential(0)", (255).toExponential(0));
show("(NaN).toFixed(2)", (NaN).toFixed(2));
show("(Infinity).toExponential(2)", (Infinity).toExponential(2));
show("(-Infinity).toPrecision(2)", (-Infinity).toPrecision(2));
