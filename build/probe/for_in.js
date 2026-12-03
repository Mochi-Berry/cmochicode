
const o = { a: 1, b: 2, c: 3 };
let s = "";
for (const k in o) { s += k + o[k]; }
console.log(s);
