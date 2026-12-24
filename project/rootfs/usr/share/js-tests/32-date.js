// Date with fixed UTC values only (no local-time getters, no current time)
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }
const utcParts = (d) => [d.getUTCFullYear(), d.getUTCMonth(), d.getUTCDate(), d.getUTCDay(), d.getUTCHours(), d.getUTCMinutes(), d.getUTCSeconds(), d.getUTCMilliseconds()].join(",");

const d1 = new Date(Date.UTC(2024, 2, 15, 10, 20, 30, 456));
show("Date.UTC", Date.UTC(2024, 2, 15, 10, 20, 30, 456));
show("toISOString", d1.toISOString());
show("getTime", d1.getTime());
show("valueOf", d1.valueOf());
show("UTC parts (y,m,d,dow,h,mi,s,ms)", utcParts(d1));
show("epoch", new Date(0).toISOString());
show("new Date(ms)", new Date(1700000000000).toISOString());
show("negative ms", new Date(-1).toISOString());
show("before 1970", new Date(Date.UTC(1969, 6, 20, 20, 17)).toISOString());
show("parse ISO with Z", new Date("2024-03-15T10:20:30Z").getTime());
show("parse ISO with ms", new Date("2024-03-15T10:20:30.123Z").toISOString());
show("parse date-only is UTC", new Date("2024-03-15").toISOString());
show("parse year-month", new Date("2024-03").toISOString());
show("parse year only", new Date("2024").toISOString());
show("parse with offset", new Date("2024-03-15T10:20:30+02:00").toISOString());
show("parse with negative offset", new Date("2024-03-15T23:30:00-05:30").toISOString());
show("Date.parse", Date.parse("2000-01-01T00:00:00.000Z"));
show("Date.parse invalid", Date.parse("not a date"));
show("Date.UTC year only", Date.UTC(2020));
show("Date.UTC two-digit year", new Date(Date.UTC(99, 0, 1)).getUTCFullYear());
show("Date.UTC month overflow", new Date(Date.UTC(2023, 12, 1)).toISOString());
show("Date.UTC negative day", new Date(Date.UTC(2024, 0, 0)).toISOString());
show("copy constructor", new Date(d1).getTime() === d1.getTime());
show("Date(y,m,..) with Date.UTC equal", new Date(Date.UTC(2024, 0, 31)).getUTCDate());
show("expanded year", new Date(Date.UTC(-1, 0, 1)).toISOString());
show("year 10000", new Date(Date.UTC(10000, 0, 1)).toISOString());
show("parse expanded year", new Date("+010000-01-01T00:00:00Z").getUTCFullYear());

const d2 = new Date(Date.UTC(2024, 0, 31, 12, 0, 0));
d2.setUTCMonth(1);
show("setUTCMonth Jan31 -> Feb", d2.toISOString());
const d3 = new Date(Date.UTC(2024, 0, 1));
d3.setUTCMonth(13);
show("setUTCMonth(13) overflow", d3.toISOString());
d3.setUTCDate(0);
show("setUTCDate(0) last day of prev month", d3.toISOString());
d3.setUTCDate(32);
show("setUTCDate(32)", d3.toISOString());
d3.setUTCHours(25, 61, 61, 1001);
show("setUTCHours overflow all", d3.toISOString());
d3.setUTCFullYear(2000, 1, 29);
show("setUTCFullYear with month/day", d3.toISOString());
d3.setUTCMinutes(-1);
show("setUTCMinutes(-1)", d3.toISOString());
d3.setUTCSeconds(90);
show("setUTCSeconds(90)", d3.toISOString());
d3.setUTCMilliseconds(-1);
show("setUTCMilliseconds(-1)", d3.toISOString());
show("setTime returns value", d3.setTime(86400000));
show("after setTime", d3.toISOString());
show("setter return value", new Date(0).setUTCFullYear(2001));

const a = new Date(Date.UTC(2024, 0, 1));
const b = new Date(Date.UTC(2024, 11, 25));
show("difference in days", (b - a) / 86400000);
show("compare", (a < b) + " " + (a > b) + " " + (a.getTime() === new Date(a).getTime()));
show("date + number is string concat", typeof (a + 1));
show("date - 0 is number", typeof (a - 0));
show("add days", new Date(a.getTime() + 45 * 86400000).toISOString());
show("day of week sequence", Array.from({ length: 7 }, (_, i) => new Date(Date.UTC(2024, 0, 1 + i)).getUTCDay()).join(""));
function isLeap(y) { return new Date(Date.UTC(y, 1, 29)).getUTCMonth() === 1; }
show("leap years", [1900, 2000, 2023, 2024, 2100, 2400].map(y => y + ":" + isLeap(y)).join(" "));
function daysInMonth(y, m) { return new Date(Date.UTC(y, m + 1, 0)).getUTCDate(); }
show("days in months 2024", Array.from({ length: 12 }, (_, m) => daysInMonth(2024, m)).join(","));
show("days in Feb 2023", daysInMonth(2023, 1));
show("day of year", (() => { const d = new Date(Date.UTC(2024, 11, 31)); return (d - Date.UTC(2024, 0, 0)) / 86400000; })());

const inv = new Date(NaN);
show("invalid getTime", inv.getTime());
show("isNaN invalid", isNaN(inv.getTime()));
show("String(invalid)", String(inv));
show("invalid from bad string", isNaN(new Date("garbage").getTime()));
show("invalid getUTCFullYear", inv.getUTCFullYear());
try { inv.toISOString(); } catch (e) { show("invalid toISOString", e.name); }
show("JSON invalid date", JSON.stringify({ d: inv }));
show("JSON date", JSON.stringify({ d: d1 }));
show("toJSON", d1.toJSON());
show("time value limit ok", new Date(8.64e15).toISOString());
show("time value beyond limit", isNaN(new Date(8.64e15 + 1).getTime()));
show("Date.UTC out of range", Date.UTC(275761, 0, 1));
show("typeof Date()", typeof Date());
show("typeof new Date()", typeof new Date(0));
show("instanceof", new Date(0) instanceof Date);
show("toString tag", Object.prototype.toString.call(new Date(0)));
show("Date.now is number", typeof Date.now());
show("Date.length", Date.length);
show("toUTCString", new Date(Date.UTC(2024, 2, 15, 10, 20, 30)).toUTCString());
show("toUTCString epoch", new Date(0).toUTCString());
show("parse toUTCString round trip", Date.parse(new Date(Date.UTC(2010, 5, 7, 8, 9, 10)).toUTCString()));
show("parse ISO string round trip", Date.parse(d1.toISOString()) === d1.getTime());
show("Symbol.toPrimitive number hint", new Date(5)[Symbol.toPrimitive]("number"));
const sorted = [new Date(Date.UTC(2022, 5, 1)), new Date(Date.UTC(2021, 0, 1)), new Date(Date.UTC(2023, 2, 3))].sort((x, y) => x - y).map(d => d.toISOString().slice(0, 10));
show("sort dates", sorted.join(" "));
function formatUTC(d) { const p = (n, w = 2) => String(n).padStart(w, "0"); return `${d.getUTCFullYear()}/${p(d.getUTCMonth() + 1)}/${p(d.getUTCDate())} ${p(d.getUTCHours())}:${p(d.getUTCMinutes())}`; }
show("custom format", formatUTC(d1));
