function s(a, b, c) { return a + b + c; }
var arr = [2, 3];
console.log("prefix", s(10, ...arr));
function p2(x, y) { return x + "|" + y; }
var strs = ["a", "b"];
console.log("str", p2(...strs));
function p1(x) { return x + "!"; }
console.log("p1", p1("hi"));
