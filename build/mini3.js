var o = { a: 1, b: "x" };
o["newkey"] = 5;
console.log("in-static", "a" in o);
console.log("keys", Object.keys(o).join(","));
var p = { q: 1 };
Object.assign(p, o);
console.log("assign", p.a, p.b, p.newkey);
