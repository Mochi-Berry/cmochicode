// opt_probe.js — prove BerryReOPT folds at build time without changing output.
var a = 2 + 3;              // constant fold -> 5
var b = "he" + "llo";       // fold -> "hello"
var c = 10 > 5;             // fold -> true
var d = typeof 42;          // fold -> "number"
var e = !0;                 // fold -> true
var f = 7 * 6 + 1;          // fold -> 43
var g = -3 + 5;             // fold -> 2
var h = "a" + "b" + "c";    // fold -> "abc" (left-assoc)
var i = 5 * 0;              // fold -> 0
var j = 1e3 + 1;            // fold -> 1001
var k = 2 ** 5;             // fold -> 32
if (1) console.log("onepath", a, b, c, d, e, f, g, h, i, j, k);
else console.log("never");
// literal propagation: x is never reassigned before use
var x = 5;
var y = x + 1;              // prop -> 5 + 1 -> fold -> 6
console.log("prop", y, x);
// a reassigned variable must NOT be propagated
var z = 7;
z = z + 1;
console.log("reassign", z); // must stay 8
// closure reads the cell, so propagation must not cross into it
var n = 3;
function reader() { return n; }
console.log("closure", reader());
