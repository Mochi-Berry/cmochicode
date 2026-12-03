var a = [1, 2, 3, 4];
var d = a.map(x => x * 2);
console.log("map", d);
var f = a.filter(x => x > 2);
console.log("filter", f);
var s = a.reduce((acc, x) => acc + x, 0);
console.log("reduce", s);
a.forEach(x => console.log("el", x));
