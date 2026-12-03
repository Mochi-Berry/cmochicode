const o = { a: { b: () => 7 } };
console.log(o?.a?.b?.());
const z = 100;
console.log("inner " + z);
let a = 0; a += 1; console.log("x" + a);