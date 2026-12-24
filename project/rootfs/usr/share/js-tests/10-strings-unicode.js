// Non-ASCII strings, surrogate pairs, escapes, code points
function show(label, v) { console.log(label + ": " + (typeof v === "string" ? JSON.stringify(v) : String(v))); }

show("'héllo'.length", "héllo".length);
show("'héllo'.toUpperCase()", "héllo".toUpperCase());
show("'ÉCOLE'.toLowerCase()", "ÉCOLE".toLowerCase());
show("'héllo'.slice(1, 3)", "héllo".slice(1, 3));
show("'héllo'.indexOf('l')", "héllo".indexOf("l"));
show("'é'.charCodeAt(0)", "é".charCodeAt(0));
show("'\\u00e9' === 'é'", "é" === "é");
show("'\\x41'", "\x41");
show("'\\u0041\\u0042'", "AB");
show("'\\u{1F600}' === '😀'", "\u{1F600}" === "😀");
show("'😀'.length", "😀".length);
show("'😀'.charCodeAt(0)", "😀".charCodeAt(0));
show("'😀'.charCodeAt(1)", "😀".charCodeAt(1));
show("'😀'.codePointAt(0)", "😀".codePointAt(0));
show("'😀'.codePointAt(1)", "😀".codePointAt(1));
show("'😀'.codePointAt(0).toString(16)", "😀".codePointAt(0).toString(16));
show("fromCodePoint(0x1F600)", String.fromCodePoint(0x1F600));
show("fromCodePoint(72, 0x1F44B)", String.fromCodePoint(72, 0x1F44B));
show("fromCharCode surrogates", String.fromCharCode(0xD83D, 0xDE00) === "😀");
try { String.fromCodePoint(0x110000); } catch (e) { show("fromCodePoint too big", e.name); }
show("'a😀b'.length", "a😀b".length);
show("[...'a😀b'].length", [..."a😀b"].length);
show("Array.from('a😀b')", Array.from("a😀b").join("|"));
show("'a😀b'.split('').length", "a😀b".split("").length);
show("'a😀b'.slice(1, 3) === '😀'", "a😀b".slice(1, 3) === "😀");
show("'a😀b'.at(-1)", "a😀b".at(-1));
show("for-of code points", (() => { const out = []; for (const ch of "x😀y🎉") out.push(ch.codePointAt(0).toString(16)); return out.join(","); })());
show("'שלום'.length", "שלום".length);
show("'שלום' reversed", "שלום".split("").reverse().join(""));
show("'日本語'.length", "日本語".length);
show("'日本語'[1]", "日本語"[1]);
show("'日本語'.charCodeAt(2)", "日本語".charCodeAt(2));
show("'Straße'.length", "Straße".length);
show("'ÀÉÎ'.toLowerCase()", "ÀÉÎ".toLowerCase());
show("'ω'.toUpperCase()", "ω".toUpperCase());
show("'é' > 'z'", "é" > "z");
show("'😀' > '\\uffff'", "😀" > "￿");
show("'naïve café'.includes('café')", "naïve café".includes("café"));
show("'naïve café'.replace('ï', 'i')", "naïve café".replace("ï", "i"));
show("'€'.charCodeAt(0)", "€".charCodeAt(0));
show("'\\0'.length", "\0".length);
show("'\\0'.charCodeAt(0)", "\0".charCodeAt(0));
show("escapes \\b\\f\\v\\r", ["\b", "\f", "\v", "\r"].map(c => c.charCodeAt(0)).join(","));
show("'\\u2028'.length", " ".length);
show("padStart with emoji", "x".padStart(5, "😀"));
show("emoji repeat length", "😀".repeat(3).length);
show("lone surrogate JSON", JSON.stringify("\ud800"));
show("pair JSON", JSON.stringify("😀"));
show("JSON escapes control", JSON.stringify("\u0001\u001f~"));
show("code points of 'Aé€😀'", [..."Aé€😀"].map(c => c.codePointAt(0)).join(" "));
show("UTF-16 units of 'Aé€😀'", Array.from({ length: "Aé€😀".length }, (_, i) => "Aé€😀".charCodeAt(i)).join(" "));
show("encodeURIComponent('é 😀')", encodeURIComponent("é 😀"));
show("decodeURIComponent", decodeURIComponent("%C3%A9%20%F0%9F%98%80"));
show("encodeURI keeps reserved", encodeURI("http://x.y/a b?q=1&r=é#h"));
show("decodeURI keeps escapes of reserved", decodeURI("%2F%20"));
try { decodeURIComponent("%E0%A4%A"); } catch (e) { show("bad URI", e.name); }
show("escape-free identifiers", (() => { const café = 1, π = 3.14; return café + π; })());
