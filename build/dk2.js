var o = { a: 1, b: "hi" };
var key = "b";
o[key] = "bye";
console.log("changed", o.b);
var unknown = "zzz";
console.log("unknown", o[unknown]);
o[unknown] = 7;
console.log("still-a", o.a);
var i;
for (i = 0; i < 2; i++) { o["a"] = o["a"] + 1; }
console.log("incr", o.a);
