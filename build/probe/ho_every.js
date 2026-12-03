
const a = [2, 4, 6];
console.log(a.every(function (x) { return x % 2 === 0; }));
console.log(a.some(function (x) { return x > 5; }));
