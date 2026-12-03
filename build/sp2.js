function s(a, b, c) { return a + b + c; }
var arr = [2, 3];
console.log("prefix", s(10, ...arr));
console.log("middle", s(...arr, 100));
console.log("more", s(...[1,2], 5));
function rest(...args) { return args.length; }
console.log("restlen", rest(1, ...arr, 9));
console.log("log", ...[7, 8]);
