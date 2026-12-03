
const o = { a: 1, b: 2 };
delete o.b;
console.log(o.a, o.b, "a" in o, "b" in o);
