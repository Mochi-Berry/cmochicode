var o = { a: 1, b: "x" };
var out = "";
for (var k in o) out += k + ":" + o[k] + " ";
console.log("keys", out);
console.log("vals", Object.keys(o).join(","));
