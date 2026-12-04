test("Array", function () {
  const a = [3, 1, 2];
  eq(a.slice().sort(), [1, 2, 3]); eq([10, 9, 1].sort(), [1, 10, 9]); eq([10, 9, 1].sort((x, y) => x - y), [1, 9, 10]);
  eq([..."hello"].sort().join(""), "ehllo"); eq([3, undefined, 1, 2].sort(), [1, 2, 3, undefined]);
  const people = [{ n: "a", age: 30 }, { n: "b", age: 20 }, { n: "c", age: 30 }, { n: "d", age: 20 }];
  eq(people.sort((p, q) => p.age - q.age).map(p => p.n).join(""), "bdac", "stable sort");
  const big = []; for (let i = 0; i < 1000; i++) big.push((i * 7919) % 1000); big.sort((x, y) => x - y); let sorted = true; for (let i = 1; i < 1000; i++) if (big[i - 1] > big[i]) sorted = false; ok(sorted);
  eq(a.map(x => x * 2), [6, 2, 4]); eq(a.filter(x => x > 1), [3, 2]); eq(a.reduce((s, x) => s + x), 6); eq(a.reduceRight((s, x) => s + x, ""), "213");
  eq([a.indexOf(2), a.indexOf(9), a.includes(1), [NaN].includes(NaN), [NaN].indexOf(NaN), a.lastIndexOf(3)], [2, -1, true, true, -1, 0]);
  eq([a.find(x => x < 3), a.findIndex(x => x < 3), a.findLast(x => x < 3), a.findLastIndex(x => x > 5), a.some(x => x > 2), a.every(x => x > 2)], [1, 1, 2, -1, true, false]);
  const b = [1, 2, 3, 4, 5];
  eq(b.splice(1, 2), [2, 3]); eq(b, [1, 4, 5]); b.splice(1, 0, "x", "y"); eq(b, [1, "x", "y", 4, 5]); eq(b.splice(-2), [4, 5]); eq(b, [1, "x", "y"]);
  eq([b.push(7, 8), b.pop(), b.shift(), b.unshift(0, 0), b], [5, 8, 1, 5, [0, 0, "x", "y", 7]]);
  eq([1, [2, [3, [4]]]].flat(), [1, 2, [3, [4]]]); eq([1, [2, [3, [4]]]].flat(Infinity), [1, 2, 3, 4]); eq([1, 2].flatMap(x => [x, x * 10]), [1, 10, 2, 20]);
  eq([1, 2, 3].reverse(), [3, 2, 1]); eq([1, 2, 3].join("-"), "1-2-3"); eq([null, undefined, 1].join(), ",,1"); eq([1, 2].concat([3], 4, [[5]]), [1, 2, 3, 4, [5]]);
  eq(new Array(3).fill(0), [0, 0, 0]); eq(Array(2).length, 2); eq(Array.of(7).length, 1); eq(new Array(1, 2), [1, 2]); eq([1, 2, 3].fill(9, 1), [1, 9, 9]);
  eq([1, 2, 3].at(-1), 3); eq([..."ab"].entries().next().value, [0, "a"]); eq([...[7, 8].keys()], [0, 1]); eq(Array.isArray([]), true); eq(Array.isArray({ length: 0 }), false);
  eq([1, 2, 3].slice(-2), [2, 3]); eq([1, 2, 3].slice(1, -1), [2]); eq([3, 1, 2].toSorted(), [1, 2, 3]); eq([1, 2].toReversed(), [2, 1]); eq([1, 2].with(0, 9), [9, 2]);
  const arr = [1, 2, 3]; arr.length = 1; eq(arr, [1]); arr[3] = 4; eq(arr.length, 4); eq(1 in arr, false); eq(arr.indexOf(undefined), -1);
  let count = 0; [1, , 3].forEach(() => count++); eq(count, 2);
  eq(Array.prototype.map.call("abc", c => c.toUpperCase()), ["A", "B", "C"]); eq(Array.prototype.slice.call({ 0: "a", 1: "b", length: 2 }), ["a", "b"]);
  const like = { length: 0 }; Array.prototype.push.call(like, "x", "y"); eq([like.length, like[1]], [2, "y"]);
  eq(Array.from("abc"), ["a", "b", "c"]); eq(Array.from(new Set([1, 1, 2])), [1, 2]); eq(Array.from({ length: 2, 0: "x" }), ["x", undefined]);
  eq(String([1, [2, 3]]), "1,2,3"); eq([1, 2, 3].toString(), "1,2,3"); eq([].reduce((a, b) => a + b, "init"), "init");
  throws(() => [].reduce((a, b) => a + b), TypeError);
  const nested = [[1, 2], [3, 4]]; eq(nested.map(([x, y]) => x * y), [2, 12]);
});
test("String", function () {
  const s = "Hello, World";
  eq([s.length, s.charAt(1), s.charCodeAt(1), s[0], s.at(-1), s.indexOf("o"), s.lastIndexOf("o"), s.includes("World"), s.startsWith("Hell"), s.endsWith("d")], [12, "e", 101, "H", "d", 4, 8, true, true, true]);
  eq([s.slice(7), s.slice(-5, -1), s.substring(7, 0), s.substr(-5, 3), s.toUpperCase(), s.toLowerCase()], ["World", "Worl", "Hello, ", "Wor", "HELLO, WORLD", "hello, world"]);
  eq(["  x ".trim(), " x ".trimStart(), " x ".trimEnd(), "5".padStart(3, "0"), "5".padEnd(3, "ab"), "ab".repeat(3)], ["x", "x ", " x", "005", "5ab", "ababab"]);
  eq("a,b,,c".split(","), ["a", "b", "", "c"]); eq("abc".split(""), ["a", "b", "c"]); eq("a,b,c".split(",", 2), ["a", "b"]); eq("abc".split(), ["abc"]);
  eq("aXbXc".replace("X", "-"), "a-bXc"); eq("aXbXc".replaceAll("X", "-"), "a-b-c"); eq("abc".replace("b", m => m.toUpperCase()), "aBc"); eq("abc".replace("b", "[$&$$]"), "a[b$]c");
  eq("a".localeCompare("b"), -1); eq("a".concat("b", 1), "ab1"); eq("abc".codePointAt(1), 98); eq(String.fromCharCode(72, 105), "Hi"); eq(String.fromCodePoint(128512).length, 2);
  eq("😀".codePointAt(0), 128512); eq([..."😀"].length, 1); eq("ÀÉ".toLowerCase(), "àé");
  // isWellFormed and toWellFormed (22.1.3.10, 22.1.3.31): a lone surrogate, leading or trailing, anywhere, becomes U+FFFD
  eq(["ab".isWellFormed(), "a\uD83D\uDE00".isWellFormed(), "a\uD83D".isWellFormed(), "\uDE00a".isWellFormed(), "".isWellFormed()], [true, true, false, false, true]);
  eq(["\uDE00a\uD83D\uDE00b\uD83Dc\uD83D".toWellFormed(), "ok".toWellFormed(), "\uDE00\uD83D".toWellFormed()], ["\uFFFDa\uD83D\uDE00b\uFFFDc\uFFFD", "ok", "\uFFFD\uFFFD"]);
  eq([String.prototype.toWellFormed.length, String.prototype.isWellFormed.call(12), String.prototype.toWellFormed.call({ toString() { return "\uD800"; } })], [0, true, "\uFFFD"]);
  throws(() => String.prototype.toWellFormed.call(null), TypeError); throws(() => String.prototype.isWellFormed.call(undefined), TypeError);
  eq("abc" < "abd", true); eq("a" + 1 + 2, "a12"); eq(1 + 2 + "a", "3a"); eq("x".concat(), "x"); eq(String(null), "null"); eq(String([1, 2]), "1,2"); eq(String({}), "[object Object]");
  eq(typeof new String("x"), "object"); eq(new String("ab").length, 2); eq(new String("ab") + "c", "abc"); eq(Object("s") instanceof String, true);
  eq(escape("äö"), "%E4%F6"); eq(unescape("%u0041"), "A"); eq(encodeURIComponent("a b&c/é"), "a%20b%26c%2F%C3%A9"); eq(decodeURIComponent("%C3%A9%20x"), "é x"); eq(encodeURI("http://x/a b?q=é"), "http://x/a%20b?q=%C3%A9");
  throws(() => decodeURIComponent("%"), URIError);
  eq("abc".at(5), undefined); eq("abc".charAt(5), ""); eq(isNaN("abc".charCodeAt(5)), true); eq("a-b_c".split("-").join("+"), "a+b_c");
});
test("Object", function () {
  const o = { b: 1, a: 2, 1: "x" };
  eq(Object.keys(o), ["1", "b", "a"]); eq(Object.values(o), ["x", 1, 2]); eq(Object.entries(o), [["1", "x"], ["b", 1], ["a", 2]]);
  eq(Object.assign({}, { a: 1 }, null, { b: 2 }), { a: 1, b: 2 }); eq(Object.fromEntries([["a", 1], ["b", 2]]), { a: 1, b: 2 }); eq(Object.fromEntries(new Map([["k", "v"]])), { k: "v" });
  eq(Object.getOwnPropertyNames("ab"), ["0", "1", "length"]); eq(Object.is(NaN, NaN), true); eq(Object.is(0, -0), false); eq(Object.hasOwn(o, "a"), true);
  const d = {}; Object.defineProperty(d, "hidden", { value: 1, enumerable: false }); Object.defineProperty(d, "acc", { get() { return 5; }, enumerable: true, configurable: true });
  eq([Object.keys(d), d.hidden, d.acc, JSON.stringify(d)], [["acc"], 1, 5, '{"acc":5}']);
  throws(() => Object.defineProperty(Object.freeze({}), "x", { value: 1 }), TypeError);
  const sealed = Object.seal({ a: 1 }); sealed.a = 2; delete sealed.a; sealed.b = 1; eq(sealed, { a: 2 }); eq(Object.isSealed(sealed), true); eq(Object.isExtensible(sealed), false);
  eq(Object.getPrototypeOf([]) === Array.prototype, true); eq(Object.getPrototypeOf(Object.create(null)), null); eq(Object.setPrototypeOf({}, null).toString, undefined);
  eq(Reflect.ownKeys({ a: 1, [Symbol.iterator]: 0 }).length, 2); eq(Reflect.has({ a: 1 }, "a"), true); eq(Reflect.apply(Math.max, null, [1, 3, 2]), 3); eq(Reflect.construct(Date, [2020, 0, 1]).getFullYear(), 2020);
  eq(Reflect.getPrototypeOf([]) === Array.prototype, true); eq(Reflect.get({ get x() { return this.y; }, y: 1 }, "x", { y: 2 }), 2);
  const counts = {}; for (const w of ["a", "b", "a"]) counts[w] = (counts[w] || 0) + 1; eq(counts, { a: 2, b: 1 });
  const big = {}; for (let i = 0; i < 100; i++) big["k" + i] = i; let total = 0; for (const k in big) total += big[k]; eq(total, 4950); delete big.k50; eq(Object.keys(big).length, 99); eq(big.k99, 99); eq(big.k50, undefined);
  eq(typeof globalThis, "object"); eq(globalThis.Array === Array, true); eq(typeof globalThis.eq, "function");
});
test("JSON", function () {
  const src = { a: [1, 2, { b: null }], s: "q\"\n\u00e9", n: -1.5e3, t: true, u: undefined, f() {}, d: new Date(0), nested: { x: [] } };
  eq(JSON.stringify(src), '{"a":[1,2,{"b":null}],"s":"q\\"\\n\u00e9","n":-1500,"t":true,"d":"1970-01-01T00:00:00.000Z","nested":{"x":[]}}');
  eq(JSON.parse('{"a":[1,2,{"b":null}],"s":"\\u0041\\n","n":-1.5e3,"e":{},"1":2}'), { 1: 2, a: [1, 2, { b: null }], s: "A\n", n: -1500, e: {} });
  eq(JSON.stringify([undefined, function () {}, NaN, Infinity]), "[null,null,null,null]"); eq(JSON.stringify("x"), '"x"'); eq(JSON.stringify(undefined), undefined); eq(JSON.stringify(null), "null");
  eq(JSON.stringify({ a: 1, b: [1, 2] }, null, 2), '{\n  "a": 1,\n  "b": [\n    1,\n    2\n  ]\n}'); eq(JSON.stringify({ a: 1, b: 2, c: 3 }, ["a", "c"]), '{"a":1,"c":3}');
  eq(JSON.stringify({ a: 1, b: "x" }, (k, v) => typeof v === "number" ? v * 2 : v), '{"a":2,"b":"x"}'); eq(JSON.parse("[1,2,3]", (k, v) => typeof v === "number" ? v + 1 : v), [2, 3, 4]);
  eq(JSON.stringify({ toJSON() { return "custom"; } }), '"custom"'); eq(JSON.parse(' [ 1 , "a" ] '), [1, "a"]); eq(JSON.parse("1e2"), 100); eq(JSON.parse('"\\ud83d\\ude00"'), "😀");
  throws(() => JSON.parse("{a:1}"), SyntaxError); throws(() => JSON.parse("[1,]"), SyntaxError); throws(() => JSON.parse(""), SyntaxError);
  const cyc = {}; cyc.self = cyc; throws(() => JSON.stringify(cyc), TypeError);
  const round = JSON.parse(JSON.stringify({ deep: { er: { est: [1, { z: "end" }] } } })); eq(round.deep.er.est[1].z, "end");
});
test("Map and Set", function () {
  const m = new Map([["a", 1], [NaN, 2]]); const k = {}; m.set(k, 3).set("a", 4).set(1, "one").set("1", "str");
  eq([m.size, m.get("a"), m.get(NaN), m.get(k), m.get({}), m.has(1), m.get(1), m.get("1")], [5, 4, 2, 3, undefined, true, "one", "str"]);
  eq([...m.keys()].length, 5); eq([...m.values()].slice(0, 2), [4, 2]); eq(m.delete(NaN), true); eq(m.delete("zz"), false); eq(m.size, 4);
  const seen = []; m.forEach((v, key) => seen.push(typeof key)); eq(seen, ["string", "object", "number", "string"]);
  for (const [key, v] of m) { if (key === "a") eq(v, 4); } m.clear(); eq(m.size, 0);
  const s = new Set([1, 2, 2, 3]); s.add(2).add(4); eq([s.size, s.has(2), s.has(5), [...s]], [4, true, false, [1, 2, 3, 4]]); s.delete(1); eq([...s.values()], [2, 3, 4]); eq([...s.entries()][0], [2, 2]);
  const uniq = [...new Set("mississippi")].join(""); eq(uniq, "misp");
  const churn = new Set(); for (let i = 0; i < 500; i++) { churn.add(i); if (i % 2) churn.delete(i - 1); } eq(churn.size, 250);
  const during = new Set([1, 2, 3, 4, 5, 6]); const visited = []; for (const v of during) { visited.push(v); if (v % 2) during.delete(v + 1); } eq(visited, [1, 3, 5]);
  const wm = new WeakMap(); const key = {}; wm.set(key, "v"); eq([wm.get(key), wm.has({}), wm.delete(key), wm.has(key)], ["v", false, true, false]); throws(() => wm.set(1, 1), TypeError);
  const ws = new WeakSet([key]); eq(ws.has(key), true);
  const m2 = new Map(); m2.set(0, "zero"); eq(m2.get(-0), "zero"); eq(new Map(Object.entries({ a: 1 })).get("a"), 1);
  eq(Object.prototype.toString.call(new Map()), "[object Map]");
});
test("Math and Number", function () {
  eq([Math.max(1, 5, 3), Math.min(), Math.max(), Math.abs(-3), Math.floor(-1.5), Math.ceil(-1.5), Math.round(2.5), Math.round(-2.5), Math.round(1.4), Math.trunc(-1.9), Math.sign(-3)], [5, Infinity, -Infinity, 3, -2, -1, 3, -2, 1, -1, -1]);
  eq([Math.sqrt(16), Math.pow(2, 8), Math.hypot(3, 4), Math.cbrt(27), Math.log2(8), Math.imul(3, 4), Math.clz32(1)], [4, 256, 5, 3, 3, 12, 31]);
  ok(Math.abs(Math.sin(Math.PI / 2) - 1) < 1e-12); const r = Math.random(); ok(r >= 0 && r < 1); ok(Math.random() !== Math.random());
  eq([Number("12"), Number(""), Number("x"), Number(null), Number(undefined), Number(true), Number([5]), Number("0b11"), Number(" 1.5 ")], [12, 0, NaN, 0, NaN, 1, 5, 3, 1.5]);
  eq([Number.isInteger(5), Number.isInteger(5.5), Number.isNaN("x"), isNaN("x"), Number.isFinite("5"), isFinite("5"), Number.isSafeInteger(2 ** 53)], [true, false, false, true, false, true, false]);
  eq([Number.MAX_SAFE_INTEGER, Number.EPSILON > 0, (1234.5).toLocaleString(), (1e6).toLocaleString(), 0.1 + 0.2], [9007199254740991, true, "1,234.5", "1,000,000", 0.30000000000000004]);
  eq([(5).toString(2), (-255).toString(16), (3.7).toFixed(0), 1e21 + "", 1e-7 + "", 123456789 * 1000 + "", (0.1).toFixed(20)], ["101", "-ff", "4", "1e+21", "1e-7", "123456789000", "0.10000000000000000555"]);
  // toFixed rounds the exact value the number holds, not a product of doubles: 1.45 is 1.4499999999999999556
  eq([(1.45).toFixed(1), (-1.5).toFixed(0), (0.000001).toFixed(7), (1.255).toFixed(2), (8.345).toFixed(2), (2.675).toFixed(2), (999.995).toFixed(2), (9.5).toFixed(0), (-0.0001).toFixed(2), (-0).toFixed(2)],
     ["1.4", "-2", "0.0000010", "1.25", "8.35", "2.67", "1000.00", "10", "-0.00", "0.00"]);
  eq([(5e-324).toFixed(3), (1e20).toFixed(2), (1e21).toFixed(2), (12345678901234567890).toFixed(0), (1.45).toFixed(20), (1e15 + 0.3).toFixed(2)],
     ["0.000", "100000000000000000000.00", "1e+21", "12345678901234567168", "1.44999999999999995559", "1000000000000000.25"]);
  eq([typeof new Number(5), new Number(5) + 1, new Boolean(false) ? 1 : 2, Boolean(""), Boolean("0"), !!NaN], ["object", 6, 1, false, true, false]);
  eq([5 / 0, -5 / 0, 0 / 0, 2 ** 31, 2 ** 32, 2 ** -1, (-8) ** (1 / 3)], [Infinity, -Infinity, NaN, 2147483648, 4294967296, 0.5, NaN]);
  eq([1e300 * 1e10, 5 % 0, -5 % 2, 5.5 % 2, 2 ** 53 + 1, 0.1 * 0.2], [Infinity, NaN, -1, 1.5, 9007199254740992, 0.020000000000000004]);
});
test("Date", function () {
  const d = new Date(Date.UTC(2024, 1, 29, 12, 30, 45, 123));
  eq([d.getTime(), d.toISOString(), d.getUTCFullYear(), d.getUTCMonth(), d.getUTCDate(), d.getUTCDay(), d.getUTCHours(), d.getUTCMilliseconds()], [1709209845123, "2024-02-29T12:30:45.123Z", 2024, 1, 29, 4, 12, 123]);
  eq(new Date("2024-02-29T12:30:45.123Z").getTime(), 1709209845123); eq(new Date("2024-02-29").getTime(), 1709164800000); eq(Date.parse("2024-02-29T12:30:45+02:00"), 1709202645000);
  eq(new Date("Thu, 29 Feb 2024 12:30:45 GMT").getTime(), 1709209845000); eq(isNaN(new Date("garbage")), true); eq(String(new Date(NaN)), "Invalid Date");
  eq(JSON.stringify({ d: new Date(0) }), '{"d":"1970-01-01T00:00:00.000Z"}'); eq(new Date(0).toUTCString(), "Thu, 01 Jan 1970 00:00:00 GMT");
  const local = new Date(2020, 11, 31, 23, 59, 59); eq([local.getFullYear(), local.getMonth(), local.getDate(), local.getHours(), local.getMinutes(), local.getSeconds()], [2020, 11, 31, 23, 59, 59]);
  local.setDate(local.getDate() + 1); eq([local.getFullYear(), local.getMonth(), local.getDate()], [2021, 0, 1]); local.setMonth(13); eq([local.getFullYear(), local.getMonth()], [2022, 1]);
  const u = new Date(0); u.setUTCFullYear(2000, 0, 1); u.setUTCHours(10, 20, 30, 40); eq(u.toISOString(), "2000-01-01T10:20:30.040Z");
  ok(Math.abs(Date.now() - new Date().getTime()) < 1000); ok(new Date() - new Date(0) > 1.7e12); ok(typeof Date() === "string"); eq(new Date(2020, 0, 1) < new Date(2020, 0, 2), true);
  eq(new Date(new Date(5)).getTime(), 5); eq(new Date(2024, 0).getDate(), 1); eq(new Date(-1).toISOString(), "1969-12-31T23:59:59.999Z"); eq(new Date(Date.UTC(1900, 0, 1)).getUTCDay(), 1);
  eq(new Date(local.toString()).getTime(), local.getTime(), "toString round trip"); eq(new Date(local.toISOString()).getTime(), local.getTime());
});
test("Date.parse", function () {
  // The Date Time String Format as 21.4.1.32 has it; other strings as Chrome reads them (each want is Edge's, in two time zones).
  const L = (y, mo, d, h = 0, mi = 0, s = 0, ms = 0) => { const t = new Date(2000, 0, 1); t.setFullYear(y, mo, d); return t.setHours(h, mi, s, ms); };
  const U = (y, mo, d, h = 0, mi = 0, s = 0, ms = 0) => { const t = new Date(0); t.setUTCFullYear(y, mo, d); return t.setUTCHours(h, mi, s, ms); };
  const cases = [
    ["2024-01-15", U(2024, 0, 15)], ["2024-01-15T10:00", L(2024, 0, 15, 10)], ["2024-01-15t10:00z", U(2024, 0, 15, 10)],
    ["2024-01-15T10:00:00+0100", U(2024, 0, 15, 9)], ["2024-01-15T24:00:00Z", U(2024, 0, 16)], ["2024-01-15T24:30Z", NaN],
    ["2024-01-15T10:00:00+01", NaN], ["2024-01-15T10:00:00,5Z", NaN], ["2024-01-15T10:00:00Z ", NaN],
    ["2024-01-15T10:00:00.1234567Z", U(2024, 0, 15, 10, 0, 0, 123)], ["0049-03-01", U(49, 2, 1)], ["0049-03-01Z", U(2049, 2, 1)],
    [" 2024-01-15", L(2024, 0, 15)], ["2024-01-15 ", L(2024, 0, 15)], ["2024-01-15 10:00", L(2024, 0, 15, 10)],
    ["2024-01-15 10:00:00.123", L(2024, 0, 15, 10, 0, 0, 123)], ["2024-01-15 10:00:00Z", U(2024, 0, 15, 10)],
    ["2024-01-15 10:00:00 -05:00", U(2024, 0, 15, 15)], ["2024/01/15", L(2024, 0, 15)], ["2024/1/15 10:00", L(2024, 0, 15, 10)],
    ["2024-1-5", L(2024, 0, 5)], ["2024.01.15", L(2024, 0, 15)], ["1/15/24", L(2024, 0, 15)], ["1/1/50", L(1950, 0, 1)],
    ["15/1/2024", NaN], ["3-1-2024", L(2024, 2, 1)], ["Jan 5", L(2001, 0, 5)], ["January 5, 2024", L(2024, 0, 5)],
    ["5 January 2024", L(2024, 0, 5)], ["Jan-15-2024", L(2024, 0, 15)], ["15-Jan-2024", L(2024, 0, 15)], ["2024-Jan-15", L(2024, 0, 15)],
    ["Feb 30 2024", L(2024, 2, 1)], ["Jan 32 2024", NaN], ["Thu, 26 Nov 2026 09:30:00 GMT", U(2026, 10, 26, 9, 30)],
    ["Thu Nov 26 2026 10:30:00 GMT+0100 (Central European Standard Time)", U(2026, 10, 26, 9, 30)],
    ["Sunday, 06-Nov-94 08:49:37 GMT", U(1994, 10, 6, 8, 49, 37)], ["Sun Nov  6 08:49:37 1994", L(1994, 10, 6, 8, 49, 37)],
    ["Mon, 25 Dec 1995 13:30:00 +0430", U(1995, 11, 25, 9)], ["Jan 15 2024 10:00:00 PST", U(2024, 0, 15, 18)],
    ["Jan 15 2024 10:00 GMT+5:30", U(2024, 0, 15, 4, 30)], ["Jan 15 2024 10:00 -5", U(2024, 0, 15, 15)], ["Jan 1 1970 +0100", NaN],
    ["11/26/2026 4:05 PM", L(2026, 10, 26, 16, 5)], ["11/26/2026 12:00 AM", L(2026, 10, 26)], ["Jan 15 2024 13:00 pm", NaN],
    ["Jan 15 2024 10:00pm", NaN], ["3/1/2024 1:2:3.4567", L(2024, 2, 1, 1, 2, 3, 456)], ["3/1/2024 1:2:3:4", L(2024, 2, 1, 1, 2, 3, 4)],
    ["Jan 15 2024 10::", L(2024, 0, 15, 10)], ["Mar 1 2024 24:00", L(2024, 2, 2)], ["Mar 1 2024 ((nested) still) 10:00", L(2024, 2, 1, 10)],
    ["Jan 15 2024 )", NaN], ["Jan 15 2024 junk", L(2024, 5, 15)], ["Jan 15 2024 XYZ", NaN], ["abc2024", NaN], ["abc 2024", L(2024, 0, 1)],
    ["Jan 15th 2024", NaN], ["Mar 1 2024​10:00", NaN], ["Mar 1 2024　10:00", L(2024, 2, 1, 10)], ["Mar 1 2024 10:00 ", NaN], ["Mar 1 2024 10:00  ", NaN],
    ["2024-01-15\u0000junk", U(2024, 0, 15)], ["10:00", NaN],
  ];
  for (const [s, want] of cases) eq(Date.parse(s), want, JSON.stringify(s));
  const d = new Date(2024, 0, 15, 10, 30); eq([Date.parse(d.toString()), Date.parse(d.toUTCString())], [d.getTime(), d.getTime()]);
});
test("Temporal (a global built on first use)", function () {
  ok("Temporal" in globalThis); eq(Object.keys(globalThis).indexOf("Temporal"), -1);
  const desc = Object.getOwnPropertyDescriptor(globalThis, "Temporal");
  eq([typeof desc.value, desc.writable, desc.enumerable, desc.configurable], ["object", true, false, true]);
  eq(Object.prototype.toString.call(Temporal), "[object Temporal]"); eq(Object.getPrototypeOf(Temporal.PlainDate), Function.prototype);
  eq(Temporal.PlainDate.from("2024-01-31").add({ months: 1 }).toString(), "2024-02-29");
  eq(Temporal.PlainDateTime.from("2020-01-31T12:30").until("2021-03-01", { largestUnit: "months" }).toString(), "P12M28DT11H30M");
  eq(Temporal.Duration.from({ hours: 25 }).round({ largestUnit: "day" }).toString(), "P1DT1H");
  eq(Temporal.Instant.fromEpochMilliseconds(0).toString(), "1970-01-01T00:00:00Z");
  eq(Temporal.ZonedDateTime.from("2020-01-01T10:00+01:00[+01:00]").withTimeZone("UTC").toString(), "2020-01-01T09:00:00+00:00[UTC]");
  eq(Temporal.ZonedDateTime.from("2020-07-01T10:00[europe/paris]").toString(), "2020-07-01T10:00:00+02:00[Europe/Paris]");
  eq(Temporal.ZonedDateTime.from("2020-03-29T02:30[Europe/Paris]").hour, 3, "a skipped time moves forward");
});
test("case mapping is Unicode's default, with the mappings that change the length and the final sigma", function () {
  // (Windows' own tables left about 900 characters out: the micro sign, Georgian, Cherokee, the titlecase digraphs)
  eq(["\u00b5\u01c5\u01c8\u10d0\u13a0\uab70\u1e9e\u2c2f\ua7c0".toUpperCase(), "\u01c5\u01c8\u01cb\u01f2\u13a0\u1e9e\u2c2f\ua7c0\u{10400}".toLowerCase()],
     ["\u039c\u01c4\u01c7\u1c90\u13a0\u13a0\u1e9e\u2c2f\ua7c0", "\u01c6\u01c9\u01cc\u01f3\uab70\u00df\u2c5f\ua7c1\u{10428}"]);
  eq(["stra\u00dfe \ufb03 \u0149 \u1f80".toUpperCase(), "\u0130 \u03a3\u03a3 \u03a3a \u0391\u03a3. A\u03a3'".toLowerCase(), "\u{1e900}\u{10cb0}".toLowerCase(), "\u{1e922}\u{16e60}".toUpperCase()],
     ["STRASSE FFI \u02bcN \u1f08\u0399", "i\u0307 \u03c3\u03c2 \u03c3a \u03b1\u03c2. a\u03c2'", "\u{1e922}\u{10cf0}", "\u{1e900}\u{16e40}"]);
});
done();
