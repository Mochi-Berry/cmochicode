var o = { a: 1, b: "x" };
o["newkey"] = 5;
console.log("in-static", "a" in o);
console.log("in-map", "newkey" in o);
console.log("in-missing", "zzz" in o);
var p = { q: 1 };
Object.assign(p, o);
console.log("assign", p.q, p.a, p.newkey);
console.log("values", Object.values(o).join(","));
