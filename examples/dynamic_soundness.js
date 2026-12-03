// Deep dynamic-typing soundness stress: coercion, truthiness, NaN/undefined,
// mixed equality/relational, dynamic object access, delete/in, dynamic returns.
// Must be byte-identical with node.
var plog = function (s) { console.log(s); };

// 1. Coercion in arithmetic
plog("a1 " + (1 + "2"));        // "12"
plog("a2 " + ("3" * "4"));      // 12
plog("a3 " + (5 - "2"));        // 3
plog("a4 " + (1 + true));       // 2
plog("a5 " + (null + 1));       // 1
plog("a6 " + (undefined + 1));  // NaN

// 2. Mixed equality / relational
plog("e1 " + (1 == "1"));       // true
plog("e2 " + (1 === "1"));      // false
plog("e3 " + (null == undefined)); // true
plog("e4 " + (null == 0));      // false
plog("e5 " + (undefined == 0)); // false
plog("e6 " + (NaN == NaN));     // false
plog("e7 " + ("5" < 10));       // true
plog("e8 " + ("10" < "5"));     // true (string compare)
plog("e9 " + (true > 0));       // true
plog("e10 " + (0 == false));    // true
plog("e11 " + ("" == false));   // true
plog("e12 " + ("0" == false));  // false (0 string vs false)

// 3. Truthiness
plog("t1 " + (0 ? "y" : "n"));       // n
plog("t2 " + ("" ? "y" : "n"));      // n
plog("t3 " + (NaN ? "y" : "n"));     // n
plog("t4 " + (null ? "y" : "n"));    // n
plog("t5 " + (undefined ? "y" : "n"));// n
plog("t6 " + ("0" ? "y" : "n"));     // y
plog("t7 " + ("false" ? "y" : "n")); // y
plog("t8 " + ([] ? "y" : "n"));      // y
plog("t9 " + ({ } ? "y" : "n"));     // y
plog("t10 " + (!NaN));               // true

// 4. typeof
plog("ty1 " + typeof 5);         // number
plog("ty2 " + typeof "x");       // string
plog("ty3 " + typeof true);      // boolean
plog("ty4 " + typeof undefined); // undefined
plog("ty5 " + typeof null);      // object
plog("ty6 " + typeof [1]);       // object
plog("ty7 " + typeof {});        // object
plog("ty8 " + typeof (function(){})); // function
plog("ty9 " + typeof 5n);        // bigint

// 5. Dynamic object access
var o = { a: 1, b: "two", c: [1, 2], d: { x: 9 } };
var k = "a";
plog("d1 " + o[k]);          // 1
plog("d2 " + o["c"][1]);     // 2
plog("d3 " + o.d.x);         // 9
plog("d4 " + ("b" in o));    // true
plog("d5 " + ("z" in o));    // false
delete o.b;
plog("d6 " + ("b" in o));    // false
plog("d7 " + o.b);           // undefined
o[k] = 42;
plog("d8 " + o.a);           // 42

// 6. Dynamic returns (function returning mixed types)
function mix(x) {
  if (x === 1) return "one";
  if (x === 2) return 2;
  if (x === 3) return { v: 3 };
  return undefined;
}
plog("m1 " + mix(1));   // one
plog("m2 " + mix(2));   // 2
plog("m3 " + mix(3).v); // 3
plog("m4 " + mix(4));   // undefined

// 7. Array with mixed types + methods
var arr = [1, "two", 3, "four"];
plog("r1 " + arr.length);      // 4
plog("r2 " + arr[1]);          // two
plog("r3 " + arr.indexOf("two")); // 1
var doubled = arr.map(function (x) { return typeof x === "number" ? x * 2 : x; });
plog("r4 " + doubled[0] + doubled[1] + doubled[2] + doubled[3]); // 2two6four
plog("r5 " + (arr.indexOf(99))); // -1

// 8. Property access chain through dynamic
var chain = { p: { q: { r: [7, 8, 9] } } };
plog("c1 " + chain.p.q.r[1]);  // 8
var dyn = "r";
plog("c2 " + chain.p.q[dyn][0]); // 7

// 9. String methods on dynamic values
plog("s1 " + "hello".toUpperCase()); // HELLO
plog("s2 " + ("a,b,c".split(",").length)); // 3
plog("s3 " + ("abc".slice(1, 3))); // bc
plog("s4 " + String(123));  // 123
plog("s5 " + String(null)); // null

// 10. Logical operators returning operands
plog("l1 " + (0 || "x"));     // x
plog("l2 " + (3 && 5));       // 5
plog("l3 " + ("" || 7));      // 7
plog("l4 " + (null && 1));    // null
plog("l5 " + (undefined || "z")); // z
