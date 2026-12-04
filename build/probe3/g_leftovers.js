// KNOWN GAPS (pre-existing, not part of permanent probes):
// 1. .length on FUNCTION — (function(){}).length should be 0 (arity);
//    boxed fn has no arity record -> undefined. number/bool `.length` FIXED.
// 2. member access on null/undefined (null.x) — emits invalid C, compile-fail.
// 3. JSON.stringify([undefined, undefined]) — array elements print as
//    "undefined" instead of being elided to null (Array.from({length:2})).
// 4. Array.from with a STATIC shape arg reads element as undefined (index
//    fields not addressable at runtime) — mapFn still runs with (undefined, i).
//
// Array.from({length:N}, fn) / Array.from("str") / mapFn on arrays FIXED.
// Part 1 (function arity):
console.log(typeof (function () {}).length);
// Part 2 (compile-fail — keep commented):
// try { null.x } catch (e) { console.log(e.name); }
