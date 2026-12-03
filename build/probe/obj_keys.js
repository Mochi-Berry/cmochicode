const o = { a: 1, b: 2, c: 3 };
console.log(Object.keys(o).join(","));
console.log(Object.values(o).join(","));
console.log(Object.entries(o).map(kv => kv[0] + "=" + kv[1]).join(","));
console.log(Object.keys({x:1, y:2, z:3}).length);
