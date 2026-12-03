let out = [];
for (const ch of "abc") out.push(ch);
console.log(out.join(","));
const arr = [10, 20];
for (const v of arr) out.push(v);
console.log(out.slice(3).join(","));
