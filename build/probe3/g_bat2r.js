// isolate bat2 residuals
console.log("A:" + "a,b,,c".split(",").filter(x => x).join("|"));
console.log("B:" + Array.from({ length: 3 }, (_, i) => i * 2).join(","));
const add = a => b => a + b;
console.log("C:" + add(10)(5));
const m = { ...{ p: 1 }, q: 2 };
console.log("D:" + JSON.stringify(m));