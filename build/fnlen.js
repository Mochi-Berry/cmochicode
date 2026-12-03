function f(a, b = 2, c) { return a; }
console.log("fnlen", f.length);
const add = (...a) => a[0] + a[1];
console.log("arrow-len", typeof add.length);
