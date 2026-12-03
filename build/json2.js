var o = { a: 1, b: "x", c: true, d: { e: 2 }, f: [1, 2] };
console.log(JSON.stringify(o));
var p = { q: 1 };
p["r"] = "z";
console.log(JSON.stringify(p));
