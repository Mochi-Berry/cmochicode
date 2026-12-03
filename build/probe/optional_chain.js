const o = { a: { b: 5 } };
const z = null;
console.log(o.a.b, o.c, o.a.b ?? "none", o.b?.c ?? "x");
console.log((o.c?.d ?? "none") === "none");
