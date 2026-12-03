
const a = [3, 1, 2];
function cmp(x, y) { return x - y; }
const s = a.sort(cmp).join(",");
console.log(s);
