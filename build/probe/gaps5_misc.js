// gap batch 5: Error props, currying, string element types in higher-order
// array methods, JS-truthiness in predicates, libc name collision, labeled
// continue + compound assign, spread merge via boxed JSON.stringify
const P = [];
const e2 = new Error("inner");
P.push(e2.name + "/" + e2.message);
const add = a => b => a + b;
P.push(String(add(10)(5)));
P.push("a,b,,c".split(",").filter(x => x).join("|"));
P.push("x,y".split(",").map(s => s.toUpperCase()).join(","));
P.push(String(["a", "", "b"].filter(x => x).length));
P.push(["", "1"].some(x => x) ? "some" : "none");
P.push("abc".split("").every(c => c) ? "all" : "no");
function log(...a) { P.push(a.join(" ")); }
log("hi", 1);
let s = 0;
outer: for (let i = 0; i < 3; i++)
  for (let j = 0; j < 3; j++) { if (j === 1) continue outer; s += i * 10 + j; }
P.push(String(s));
const merged = { ...{ p: 1 }, q: 2 };
P.push(JSON.stringify(merged));
P.push(Object.keys(merged).join(","));
console.log(P.join("|"));