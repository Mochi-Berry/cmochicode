// probe: Map.delete, Set.delete, object-spread, concat leak after compound-assign
const m = new Map(); m.set("a", 1);
console.log(m.delete("a"), m.has("a"), m.delete("a"), m.has("a"));
const s = new Set([1, 2, 3]);
console.log(s.delete(2), s.has(2), s.size);
const o = { p: 1, q: 2 };
const mrg = { ...o, r: 3 };
console.log(JSON.stringify(mrg), mrg.p, mrg.q, mrg.r);
let acc = "";
acc += "0"; acc += 1; acc += 2;
console.log("acc1=" + acc);
const obj = { v: 1 };
obj.v += 4;
console.log("obj=" + obj.v, "n=" + (obj.v + 1));
let top = 1; top += 1;
console.log("top=" + top, "str=" + (top + "x"));
console.log("DONE");