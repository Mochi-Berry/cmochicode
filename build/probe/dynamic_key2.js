const o = { a: 1 };
const k = "b";
o[k] = 2;
console.log(o.a, o.b, "b" in o);
delete o.b;
console.log(o.b, "b" in o);
const kk = "a";
console.log(o[kk]);
