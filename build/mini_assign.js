var o = { a: 1, b: "x" };
var p = { q: 1 };
Object.assign(p, o);
console.log("assign", p.a, p.b);
