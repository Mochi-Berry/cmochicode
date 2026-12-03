function add(a, b) { return a + b; }
console.log("direct", add(2, 3));
var f = add;
console.log("via var", f(4, 5));
var arr = [];
arr.push(add);
console.log("via arr", arr[0](6, 7));
console.log("print fn", add);
