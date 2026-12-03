var o = { a: 1, b: "x" };
o["newkey"] = 5;
var p = { q: 1 };
Object.assign(p, o);
console.log("assign", p.q, p.a, p.b, p.newkey);
