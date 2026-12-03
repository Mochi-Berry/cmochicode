// edge-case batch 1: control flow, closures, operators
const out = [];
function log(...a){ out.push(a.map(x => Array.isArray(x) ? "["+x.join(",")+"]" : typeof x === "object" && x ? JSON.stringify(x) : String(x)).join(" ")); }

// labeled continue with update clause
let s = 0;
outer: for (let i = 0; i < 3; i++) {
  for (let j = 0; j < 3; j++) {
    if (j === 1) continue outer;
    s += i * 10 + j;
  }
}
log(s);

// switch fallthrough sum
function sw(x) {
  let r = 0;
  switch (x) {
    case 1: r += 1;
    case 2: r += 2; break;
    case 3: r += 3;
    default: r += 100;
  }
  return r;
}
log(sw(1), sw(2), sw(3), sw(9));

// try/finally return precedence
function tf() {
  try { return 1; } finally { out.push("f"); }
}
log(tf());

// finally overriding return
function tf2() {
  try { return 1; } finally { return 2; }
}
log(tf2());

// do-while
{ let i = 0, acc = ""; do { acc += i; i++; } while (i < 4); log(acc); }

// ternary chains + nullish
const n = null;
log(n ?? "dflt", 0 ?? "x", undefined ?? null ?? "chain");

// chained optional call
const o2 = { a: { b: () => 7 } };
log(o2?.a?.b?.(), o2?.z?.b?.(), o2.a?.b?.());

// computed member + delete
const obj = { x: 1, y: 2 };
const k = "x";
delete obj[k];
log(Object.keys(obj).join(","));

// spread into call
function sum3(a, b, c) { return a + b + c; }
log(sum3(...[1, 2, 3]));

// IIFE + recursion
const fact = (function f(n) { return n <= 1 ? 1 : n * f(n - 1); });
log(fact(5));

// template with expression + nesting
const nm = "world";
log(`hi ${`inner ${1 + 1}`} ${nm}`);

// array methods chain
log([1,2,3,4,5].filter(x => x % 2).map(x => x * x).reduce((a, b) => a + b, 0));

// string padStart/repeat/slice
log("5".padStart(3, "0"), "ab".repeat(3), "hello world".slice(6));

log("DONE");
console.log(out.join("\n"));