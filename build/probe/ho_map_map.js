
const a = [1, 2, 3];
const b = a.map(function (x) { return x + 1; }).map(function (x) { return x * 10; });
console.log(b.join(","));
