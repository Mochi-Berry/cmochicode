// Block lexical scoping + optional chaining + concise-arrow void body
const o = [];
const P = (line) => { o.push(String(line)); };
const OBJ = (...a) => o.push(a.map(x => Array.isArray(x) ? "["+x.join(",")+"]" : typeof x === "object" && x !== null ? JSON.stringify(x) : String(x)).join(" "));

// optional chaining on method-valued fields (was: type-mismatch compile error)
const cfg = { a: { b: () => 7 } };
OBJ(cfg?.a?.b?.(), cfg?.z?.b?.(), cfg.a?.b?.());

// bare block at top level with let + do-while (was: undeclared i/acc)
{ let i = 0, acc = ""; do { acc += i; i++; } while (i < 4); OBJ(acc); }

// block-local shadow does not collide / leak past the block
{ let z = 0; { let z = 99; z += 1; OBJ("inner-not-shadow-check"); } OBJ("outer " + z); }

// concise arrow whose body is a void call (push) still compiles + runs
const arr = [];
const push = (x) => arr.push(x);
push(1); push(2);
OBJ(arr.length);

// Number.prototype.toString(radix): 2..36, default 10, case conversion
OBJ((255).toString(16), (10).toString(2), (255).toString(8), (15).toString(16).toUpperCase());

// Array.prototype.flatMap splices the callback's array one level
OBJ([1, 2].flatMap(x => [x, x * 10]).join(","));

P("DONE");
console.log(o.join("\n"));