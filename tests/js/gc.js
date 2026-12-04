test("garbage collection under load", function () {
  let keep = [];
  for (let round = 0; round < 40; round++) {
    const junk = [];
    for (let i = 0; i < 20000; i++) junk.push({ id: i, name: "item" + i, tags: [i, i + 1], fn: () => i });
    keep.push(junk[round].fn, junk[19999].name);
    if (keep.length > 20) keep = keep.slice(10);
  }
  eq(keep[keep.length - 1], "item19999"); eq(typeof keep[keep.length - 2], "function"); eq(keep[keep.length - 2](), 39);
  const m = new Map(); for (let i = 0; i < 100000; i++) { m.set("k" + (i % 500), { v: i }); } eq(m.size, 500); eq(m.get("k499").v, 99999);
  let s = ""; for (let i = 0; i < 20000; i++) s += String.fromCharCode(97 + (i % 26)); eq(s.length, 20000); eq(s.slice(-3), "def");
  function Node(v, next) { this.v = v; this.next = next; } let list = null; for (let i = 0; i < 200000; i++) list = new Node(i, i % 1000 ? list : null);
  let len = 0; for (let n = list; n; n = n.next) len++; eq(len, 1000);
  const closures = []; for (let i = 0; i < 50000; i++) { const big = [i, i, i]; closures[i % 100] = () => big[0]; } eq(closures[99](), 49999);
  function* g() { for (let i = 0; i < 30000; i++) yield { i }; } let last; for (const o of g()) last = o; eq(last.i, 29999);
  const parts = []; for (let i = 0; i < 30000; i++) parts.push(JSON.parse(JSON.stringify({ a: [i, { b: "x" + i }] })).a[1].b); eq(parts[29999], "x29999");
  const sorted = Array.from({ length: 50000 }, (_, i) => ({ k: (i * 7919) % 50000 })).sort((a, b) => a.k - b.k); eq([sorted[0].k, sorted[49999].k], [0, 49999]);
});
test("speed sanity", function () {
  const t0 = Date.now(); let x = 0; for (let i = 0; i < 3000000; i++) { x = (x + i * 2) % 1000003; } const loopMs = Date.now() - t0;
  function fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); } const t1 = Date.now(); eq(fib(27), 196418); const fibMs = Date.now() - t1;
  const t2 = Date.now(); const arr = []; for (let i = 0; i < 300000; i++) arr.push(i * 2); const total = arr.map(v => v + 1).filter(v => v % 3 == 0).reduce((a, b) => a + b, 0); const arrMs = Date.now() - t2;
  const t3 = Date.now(); const o = {}; for (let i = 0; i < 200000; i++) o["key" + (i % 1000)] = i; let str = ""; for (let i = 0; i < 100000; i++) str += "ab"; const strMs = Date.now() - t3;
  console.log("timings ms: loop3M=" + loopMs + " fib27=" + fibMs + " array300k=" + arrMs + " props+strings=" + strMs);
  ok(typeof x === "number" && total > 0 && str.length === 200000); ok(loopMs < 3000 && fibMs < 3000, "too slow");
});
test("appending to a long string takes time in step with its length", function () {
  // (a rope's text is counted when it is flattened; when each append counted a share of the whole string, the
  // collector ran every few appends once the string was long, and walked all of it: a million took 13 s)
  const t0 = Date.now(); let s = ""; for (let i = 0; i < 1000000; i++) s += "ab"; const appendMs = Date.now() - t0;
  eq(s.length, 2000000); eq(s.slice(-3), "bab"); eq(s.charCodeAt(1999999), 98);
  let grown = "", sum = 0; const piece = "x".repeat(500);
  for (let i = 0; i < 2000; i++) { grown += piece; sum += grown.charCodeAt(grown.length - 1); }  // flattened at each step
  eq([grown.length, sum], [1000000, 240000]);
  console.log("timings ms: append1M=" + appendMs);
  ok(appendMs < 3000, "appending is too slow: " + appendMs);
});
test("objects with many properties: delete and for-in", function () {
  // (a delete leaves a hole where the property was, so the others keep their places; for-in checks the keys it has
  // seen with a set: both were linear per key, and 40,000 keys took seconds)
  const o = {}, n = 40000;
  for (let i = 0; i < n; i++) o["k" + i] = i;
  const t0 = Date.now(); for (let i = 0; i < n; i += 2) delete o["k" + i]; const deleteMs = Date.now() - t0;
  const t1 = Date.now(); let count = 0, sum = 0; for (const k in o) { count++; sum += o[k]; } const forInMs = Date.now() - t1;
  eq([count, sum, Object.keys(o).length], [20000, 400000000, 20000]);
  eq(Object.keys(o).slice(0, 3), ["k1", "k3", "k5"]); eq(Object.keys(o).slice(-1), ["k39999"]);
  eq(["k0" in o, o.hasOwnProperty("k2"), o.k2, o.k3], [false, false, undefined, 3]);
  o.k0 = "again"; o.k39999 = "kept";  // a deleted key comes back at the end; an existing one keeps its place
  eq(Object.keys(o).slice(-2), ["k39999", "k0"]); eq(Object.entries(o).slice(-1), [["k0", "again"]]);
  const s1 = Symbol("a"), s2 = Symbol("b"); o[s1] = 1; o[s2] = 2; delete o[s1];
  eq(Reflect.ownKeys(o).slice(-2), ["k0", s2]); eq(Object.getOwnPropertySymbols(o), [s2]);
  eq(Object.keys({ ...o }).length, 20001); eq(Object.keys(Object.assign({}, o)).length, 20001); eq(JSON.stringify(o).length > 200000, true);
  for (let i = 1; i < n - 2; i += 2) delete o["k" + i];  // most of them: the holes are closed up
  eq(Object.keys(o), ["k39999", "k0"]); eq(JSON.stringify(o), '{"k39999":"kept","k0":"again"}');
  Object.freeze(o); eq([Object.isFrozen(o), delete o.k0, o.k0], [true, false, "again"]);
  const seen = []; const p = { a: 1, b: 2 }; for (let i = 0; i < 20; i++) p["x" + i] = i;
  for (const k in p) { seen.push(k); if (k === "a") { delete p.b; delete p.x5; } }  // what is deleted before it is reached is not visited
  eq([seen.length, seen.includes("b"), seen.includes("x5")], [20, false, false]);
  const proto = { shadowed: 1, inherited: 2 }; const child = Object.create(proto);
  for (let i = 0; i < 20; i++) child["c" + i] = i;
  Object.defineProperty(child, "shadowed", { value: 3, enumerable: false });  // a non-enumerable own key hides the prototype's
  const keys = []; for (const k in child) keys.push(k); eq([keys.length, keys.includes("shadowed"), keys[20]], [21, false, "inherited"]);
  globalThis.manyPropsTemp = 1; delete globalThis.manyPropsTemp; let globals = 0; for (const k in globalThis) globals++; ok(globals >= 0);
  console.log("timings ms: delete20k=" + deleteMs + " forIn20k=" + forInMs);
  ok(deleteMs < 2000 && forInMs < 2000, "delete or for-in too slow: " + deleteMs + ", " + forInMs);
});
done();
