function add(a, b) { return a + b; }
console.log("add3", add(3));
var arr = [3];
console.log("spread1", add(...arr));
console.log("undef", add(3, undefined));
