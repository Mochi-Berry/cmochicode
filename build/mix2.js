var o = { a: 1 };
o.a = true;
console.log("bool-write", o.a);
o.a = 2.5;
console.log("double-write", o.a);
o.b = "hi";
o.b = 42;
console.log("str-write", o.b);
console.log("full", o);
