const [a, b = 7, ...rest] = [1, undefined, 3, 4, 5];
console.log(a, b, rest.join(","));
const [x, [y, z]] = [1, [2, 3]];
console.log(x, y, z);
const { p: q = 9 } = {};
console.log(q);
