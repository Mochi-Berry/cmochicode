function s(a, b, c) { return a + b + c; }
var arr = [1, 2, 3];
console.log("sum2", s(...arr));
function rest(...args) { return args.length; }
console.log("rest", rest(...arr));
