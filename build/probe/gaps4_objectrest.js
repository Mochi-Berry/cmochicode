// probe: object-rest + param destructuring (gaps closed this session)
const { q, ...rest } = { q: 1, b: 2, c: 3 };
console.log(q, rest.b, rest.c, JSON.stringify(rest));
let [x = 1, y = 5, ...ts] = [];
console.log(x, y, JSON.stringify(ts));
function f({ q, ...r } = {}) { return q + ":" + r.w + r.e; }
console.log(f({ q: 9, w: "w", e: "e" }));
function g({ a = 1, b = 2 } = {}) { return a * 10 + b; }
console.log(g({ a: 5 }));
const { m, ...mr } = { m: 1, n: 2 };
console.log(m, mr.n, JSON.stringify(mr));
console.log("DONE");