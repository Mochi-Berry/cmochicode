const arr = [];
const push = (x) => arr.push(x);
push(1);
push(2);
console.log(arr.length);
const del = (m, k) => { m.delete(k); };
const mm = new Map();
del(mm, "a");
console.log(mm.size);