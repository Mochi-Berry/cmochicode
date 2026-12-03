const o = { name: "x", nums: [1, 2, 3], nested: { ok: true, n: null } };
const j = JSON.stringify(o);
console.log(j);
const back = JSON.parse(j);
console.log(back.name, back.nums[1], back.nested.ok, back.nested.n);
