const o = { a: 1, b: 2 };
const k = "b";
console.log(o["a"]);
console.log(o[k]);
const key = "dyn";
const o2 = {};
o2[key] = 42;
console.log(o2.dyn);
