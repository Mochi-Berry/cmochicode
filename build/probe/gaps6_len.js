// gaps6_len.js — `.length` on primitives (member read on boxed/primitive receivers)
// JS: `(true).length`, `(5).length` are undefined (no String/Array boxing).
// FIXED: primitive numeric/bool receiver member read -> mochi_undef()
//        (was `<num>->field` C error / folded `0` under typeof);
//        boxed `.length` routes through mochi_val_get (string/array length, else undef).
console.log(typeof (true).length);
console.log(typeof (5).length);
console.log(typeof ("ab".length));
const b = [1, 2, 3];
console.log(b.length);
const s = "hello";
console.log(s.length);
const o = { length: 7 };
console.log(o.length);
// boxed path: a value typed mochi_val at runtime
const v = [9, 8];
console.log(v.length);
console.log("end");
