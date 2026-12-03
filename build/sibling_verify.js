// Verify the sibling-workstream features before committing them together.
// 1. `&&`/`||` must return the OPERAND, not a coerced bool (3 && 5 === 5).
console.log("and-op", 3 && 5);          // 5
console.log("or-op", 0 || "x");         // "x"
console.log("and-bool", (1 === 1) && (2 === 2));  // true

// 2. Inline function expression call.
console.log("iife", (function (a) { return a * 2; })(21));   // 42
console.log("arrow-iife", ((x) => x + 1)(41));                // 42

// 3. Nested destructuring.
var o = { a: { b: 7 }, c: [1, 2] };
var { a: { b }, c: [c0] } = o;
console.log("destr-nested", b, c0);     // 7 1
