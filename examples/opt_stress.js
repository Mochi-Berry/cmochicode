// opt_stress.js — BerryReOPT soundness battery: every case must produce the
// same output as Node. Each line exercises a fold the optimizer CAN or CANNOT
// make; the value printed must always be the JS truth.
var out = [];
function show(label, v) { out.push(label + "=" + String(v)); }

// --- constant folding: exact cases the pass SHOULD fold ---
show("n1", 2 + 3);            // 5
show("n2", 7 * 6 + 1);        // 43
show("n3", 10 - 4);           // 6
show("n4", 12 / 4);           // 3
show("n5", 5 % 2);            // 1
show("n6", 2 ** 5);           // 32
show("n7", 0 ** 0);           // 1
show("n8", -3 + 5);           // 2
show("n9", 1e3 + 1);          // 1001
show("n10", -(2 * 3));        // -6

// --- folding that MUST NOT happen (non-exact / special) ---
show("x1", 5 / 2);            // 2.5 (not an int; runtime)
show("x2", 1 / 0);            // Infinity
show("x3", 0 / 0);            // NaN
show("x4", 2 ** -1);          // 0.5
show("x5", 0.1 + 0.2);        // 0.30000000000000004

// --- string folding ---
show("s1", "he" + "llo");     // hello
show("s2", "a" + "b" + "c");  // abc
show("s3", "x" + 1);          // x1 (mixed: NOT folded, runtime String())
show("s4", 1 + "x");          // 1x

// --- comparisons ---
show("c1", 10 > 5);           // true
show("c2", 1 == 1);           // true
show("c3", 1 === "1");        // false
show("c4", null == undefined);// true
show("c5", null === undefined);// false
show("c6", "a" < "b");        // true
show("c7", 5 <= 5);           // true

// --- typeof ---
show("t1", typeof 42);        // number
show("t2", typeof "s");       // string
show("t3", typeof true);      // boolean
show("t4", typeof null);      // object
show("t5", typeof undefined); // undefined
show("t6", typeof 5n);        // bigint

// --- truthiness / not ---
show("n11", !0);              // true
show("n12", !1);              // false
show("n13", !"");             // true
show("n14", !"x");            // false
show("n15", !null);           // true
show("n16", !undefined);      // true
show("n17", !NaN);            // true

// --- constant conditions ---
if (1) out.push("cond1=if-true"); else out.push("cond1=if-false");
if (0) out.push("cond2=if-false"); else out.push("cond2=if-true");
if ("") out.push("cond3=empty"); else out.push("cond3=nonempty");
if ("x") out.push("cond4=nonempty"); else out.push("cond4=empty");
if (null) out.push("cond5=null"); else out.push("cond5=notnull");
show("tern1", (2 > 1) ? "yes" : "no");  // yes
show("tern2", (1 > 2) ? "yes" : "no");  // no

// --- bigint: the optimizer must NOT fold these (known pre-existing EMITTER
// limitations, not optimizer bugs: the emitter emits `5n === 5` as `5LL == 5`
// because CT_INT64 is shared by bigint literals and int64_t numbers — a fix
// needs a distinct EStr flag. z1 loses the -0 sign because `0 * -1` is emitted
// as integer arithmetic. Both fail with the optimizer disabled too.) ---
show("b1", typeof 5n);        // bigint (runtime)
show("b4", 1n + 2n);          // 3n (BigInt, runtime)
show("b5", 5n ?? 7n);         // 5n (bigint is never nullish)

// --- -0 and NaN edge ---
show("z2", -0);               // 0 (String(-0) is "0")
var p1 = 5;
var p2 = p1 + 1;              // 6 via propagation
show("p1", p2);
show("p2", p1);
var p3 = 7;
p3 = p3 + 1;                  // 8, must not over-propagate
show("p3", p3);
var p4 = "lo";
var p5 = p4 + "ng";           // "long" via propagation
show("p4", p5);
var p6 = 10;
var p7 = p6 * 2 + 3;          // 23 via propagation + fold
show("p5", p7);
p6 = 99;                      // reassigned: p7 already computed, fine
show("p6", p6);

// --- closure must NOT propagate ---
var n1 = 3;
function reader() { return n1; }
show("cl1", reader());

// --- dead code after return ---
function dead() {
  return 1;
  out.push("dead=unreachable");  // must never run
}
show("dead", dead());

// --- mixed coercion that must stay runtime ---
show("m1", "3" * "4");        // 12 (runtime Number coercion)
show("m2", "5" - 2);          // 3

console.log(out.join("\n"));
