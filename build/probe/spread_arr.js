const a = [1, 2], b = [3, 4];
console.log([...a, ...b, 5].join(","));
function sum(x, y, z){ return x + y + z; }
console.log(sum(...a), sum(...[7, 8, 9]));
const c = [...a]; c.push(99);
console.log(c.join(","), a.join(","));
