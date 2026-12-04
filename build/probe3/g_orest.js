const { a, ...rest } = { a: 1, b: 2, c: 3 };
console.log(a, Object.keys(rest).join(""), rest.b, rest.c);
const [p, ...t] = [1, 2, 3];
console.log(p, t.length, t.join(","));
function f({ q, ...r } = {}) { return q + ":" + Object.keys(r).join(""); }
console.log(f({ q: 9, w: 1, e: 2 }));