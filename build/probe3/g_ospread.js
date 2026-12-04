const merged = { ...{ p: 1, q: 2 }, r: 3 };
console.log(JSON.stringify(merged));
console.log(Object.keys(merged).join(","), merged.p, merged.q, merged.r);
const base = { a: 1, b: 2 };
const over = { ...base, b: 9 };
console.log(over.a, over.b);
const arr = [...[1, 2], ...[3]];
console.log(arr.length, arr.join(","));