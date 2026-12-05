// fn.length: params before first default/rest
function f1(a, b) { return a; }
function f2(a, b = 5) { return a; }
function f3(a, ...rest) { return a; }
function f4(a, b, c = 1, d) { return a; }
const af1 = (a, b) => a;
const af2 = (a, b = 5, c) => a;
const af3 = (...rest) => 0;
const af0 = () => 1;
var o = { m(a, b, c) { return a; } };
console.log("f1:" + f1.length, "f2:" + f2.length, "f3:" + f3.length, "f4:" + f4.length);
console.log("af1:" + af1.length, "af2:" + af2.length, "af3:" + af3.length, "af0:" + af0.length);
console.log("method:" + o.m.length);
console.log("add:" + (function add(a,b){return a+b;}).length);
console.log("ctor:" + String.length, "arr:" + Array.length);
